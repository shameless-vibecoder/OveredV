// SPDX-License-Identifier: MIT
package psnr

import (
	"bytes"
	"context"
	"crypto/rand"
	"crypto/tls"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"
)

const (
	rpcnHeaderSize       = 15
	rpcnProtoVersion     = 34
	rpcnPktRequest       = 0
	rpcnPktReply         = 1
	rpcnPktServerInfo    = 3
	rpcnCmdLogin         = 0
	rpcnCmdTerminate     = 1
	rpcnCmdCreate        = 2
	rpcnCmdDelete        = 3
	rpcnCmdSendToken     = 4
	rpcnCmdSendReset     = 5
	rpcnCmdResetPass     = 6
	rpcnMaxPacketBytes   = 512 * 1024
	rpcnSessionCookie    = "overedv_session"
	rpcnSessionTTL       = 24 * time.Hour
	rpcnMaxWebSessions   = 4096
	rpcnMaxUserSessions  = 4
	rpcnMaxLimitEntries  = 4096
	rpcnMaxInflightDials = 16
)

type rpcnFriendView struct {
	Username string `json:"username"`
	Online   bool   `json:"online"`
	Title    string `json:"title,omitempty"`
	Status   string `json:"status,omitempty"`
}

type rpcnWebSession struct {
	Username     string           `json:"username"`
	OnlineName   string           `json:"online_name"`
	UserID       int64            `json:"user_id"`
	Friends      []rpcnFriendView `json:"friends"`
	ReqSent      []string         `json:"requests_sent"`
	ReqReceived  []string         `json:"requests_received"`
	BlockedCount int              `json:"blocked_count"`
	CreatedAt    time.Time        `json:"-"`
	ExpiresAt    time.Time        `json:"-"`
}

type rpcnAuthBucket struct {
	at    time.Time
	count int
}

type rpcnWebStore struct {
	mu           sync.Mutex
	sessions     map[string]rpcnWebSession
	limits       map[[32]byte]*rpcnAuthBucket
	userLimits   map[string]*rpcnAuthBucket
	lastIPSweep  time.Time
	lastUsrSweep time.Time
	dialSem      chan struct{}
}

func newRPCNWebStore() *rpcnWebStore {
	return &rpcnWebStore{
		sessions:   make(map[string]rpcnWebSession),
		limits:     make(map[[32]byte]*rpcnAuthBucket),
		userLimits: make(map[string]*rpcnAuthBucket),
		dialSem:    make(chan struct{}, rpcnMaxInflightDials),
	}
}

func (st *rpcnWebStore) allowAuth(key [32]byte) bool {
	st.mu.Lock()
	defer st.mu.Unlock()
	now := time.Now()
	b := st.limits[key]
	if b == nil {
		if len(st.limits) >= rpcnMaxLimitEntries {
			if now.Sub(st.lastIPSweep) < time.Second {
				return false
			}
			st.lastIPSweep = now
			for k, v := range st.limits {
				if now.Sub(v.at) > 2*time.Minute {
					delete(st.limits, k)
				}
			}
			if len(st.limits) >= rpcnMaxLimitEntries {
				return false
			}
		}
		b = &rpcnAuthBucket{at: now}
		st.limits[key] = b
	}
	if now.Sub(b.at) >= time.Minute {
		b.at = now
		b.count = 0
	}
	if b.count >= 12 {
		return false
	}
	b.count++
	return true
}

func (st *rpcnWebStore) allowUser(username string) bool {
	u := strings.ToLower(strings.TrimSpace(username))
	if u == "" {
		return true
	}
	st.mu.Lock()
	defer st.mu.Unlock()
	now := time.Now()
	b := st.userLimits[u]
	if b == nil {
		if len(st.userLimits) >= rpcnMaxLimitEntries {
			if now.Sub(st.lastUsrSweep) < time.Second {
				return false
			}
			st.lastUsrSweep = now
			for k, v := range st.userLimits {
				if now.Sub(v.at) > 2*time.Minute {
					delete(st.userLimits, k)
				}
			}
			if len(st.userLimits) >= rpcnMaxLimitEntries {
				return false
			}
		}
		b = &rpcnAuthBucket{at: now}
		st.userLimits[u] = b
	}
	if now.Sub(b.at) >= time.Minute {
		b.at = now
		b.count = 0
	}
	if b.count >= 10 {
		return false
	}
	b.count++
	return true
}

func (st *rpcnWebStore) putSession(sess rpcnWebSession, replaceTok string) (string, error) {
	var raw [32]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return "", err
	}
	tok := hex.EncodeToString(raw[:])
	now := time.Now()
	sess.CreatedAt = now
	sess.ExpiresAt = now.Add(rpcnSessionTTL)

	st.mu.Lock()
	defer st.mu.Unlock()
	if replaceTok != "" {
		delete(st.sessions, replaceTok)
	}
	// Sweep expired sessions first
	for k, v := range st.sessions {
		if now.After(v.ExpiresAt) {
			delete(st.sessions, k)
		}
	}
	// Enforce per-username cap (evict oldest session for this user if exceeded)
	var userKeys []string
	for k, v := range st.sessions {
		if strings.EqualFold(v.Username, sess.Username) {
			userKeys = append(userKeys, k)
		}
	}
	for len(userKeys) >= rpcnMaxUserSessions {
		oldestIdx := 0
		for i := 1; i < len(userKeys); i++ {
			if st.sessions[userKeys[i]].CreatedAt.Before(st.sessions[userKeys[oldestIdx]].CreatedAt) {
				oldestIdx = i
			}
		}
		delete(st.sessions, userKeys[oldestIdx])
		userKeys = append(userKeys[:oldestIdx], userKeys[oldestIdx+1:]...)
	}
	// Enforce global cap by evicting oldest session (prevents 24h portal lockout DoS)
	for len(st.sessions) >= rpcnMaxWebSessions {
		var oldestKey string
		var oldestAt time.Time
		for k, v := range st.sessions {
			if oldestKey == "" || v.CreatedAt.Before(oldestAt) {
				oldestKey = k
				oldestAt = v.CreatedAt
			}
		}
		if oldestKey == "" {
			break
		}
		delete(st.sessions, oldestKey)
	}
	st.sessions[tok] = sess
	return tok, nil
}

func (st *rpcnWebStore) getSession(tok string) (rpcnWebSession, bool) {
	if len(tok) != 64 {
		return rpcnWebSession{}, false
	}
	st.mu.Lock()
	defer st.mu.Unlock()
	s, ok := st.sessions[tok]
	if !ok || time.Now().After(s.ExpiresAt) {
		if ok {
			delete(st.sessions, tok)
		}
		return rpcnWebSession{}, false
	}
	return s, true
}

func (st *rpcnWebStore) deleteSession(tok string) {
	if tok == "" {
		return
	}
	st.mu.Lock()
	delete(st.sessions, tok)
	st.mu.Unlock()
}

func (st *rpcnWebStore) deleteUserSessions(username string) {
	if username == "" {
		return
	}
	st.mu.Lock()
	for k, v := range st.sessions {
		if strings.EqualFold(v.Username, username) {
			delete(st.sessions, k)
		}
	}
	st.mu.Unlock()
}

func parseTrustedProxies(spec string) []*net.IPNet {
	if strings.TrimSpace(spec) == "" {
		spec = "127.0.0.1/32,::1/128"
	}
	var out []*net.IPNet
	for _, raw := range strings.Split(spec, ",") {
		part := strings.TrimSpace(raw)
		if part == "" {
			continue
		}
		if _, cidr, err := net.ParseCIDR(part); err == nil {
			out = append(out, cidr)
			continue
		}
		if ip := net.ParseIP(part); ip != nil {
			bits := 128
			if ip4 := ip.To4(); ip4 != nil {
				ip = ip4
				bits = 32
			}
			out = append(out, &net.IPNet{IP: ip, Mask: net.CIDRMask(bits, bits)})
		}
	}
	return out
}

func (s *Server) isTrustedProxy(ip net.IP) bool {
	if ip == nil {
		return false
	}
	for _, n := range s.trustedProxies {
		if n.Contains(ip) {
			return true
		}
	}
	return false
}

func rpcnErrorText(code byte) string {
	switch code {
	case 0:
		return "OK"
	case 1:
		return "Malformed request"
	case 2:
		return "Operation not enabled on this server"
	case 3:
		return "Invalid username, email, or input format"
	case 4:
		return "Please wait before requesting another email (24h cooldown)"
	case 5, 7, 8:
		return "Invalid username or password"
	case 6:
		return "Account is currently signed in elsewhere"
	case 9:
		return "First-time sign-in requires the verification code from your email"
	case 10:
		return "Account creation failed"
	case 11:
		return "Username is already taken"
	case 12:
		return "Email provider is not accepted"
	case 13:
		return "An account with this email already exists"
	case 24:
		return "Server database error"
	case 25:
		return "Could not send verification email — try again shortly"
	default:
		return "RPCN server rejected the request"
	}
}

func rpcnReadPacket(r io.Reader) (pktType byte, cmd uint16, pktID uint64, payload []byte, err error) {
	var hdr [rpcnHeaderSize]byte
	if _, err = io.ReadFull(r, hdr[:]); err != nil {
		return 0, 0, 0, nil, err
	}
	pktType = hdr[0]
	cmd = binary.LittleEndian.Uint16(hdr[1:3])
	total := binary.LittleEndian.Uint32(hdr[3:7])
	pktID = binary.LittleEndian.Uint64(hdr[7:15])
	if total < rpcnHeaderSize || total > rpcnMaxPacketBytes {
		return 0, 0, 0, nil, errors.New("invalid rpcn packet length")
	}
	bodyLen := total - rpcnHeaderSize
	if bodyLen > 0 {
		payload = make([]byte, bodyLen)
		if _, err = io.ReadFull(r, payload); err != nil {
			return 0, 0, 0, nil, err
		}
	}
	return pktType, cmd, pktID, payload, nil
}

func rpcnWriteRequest(w io.Writer, cmd uint16, pktID uint64, body []byte) error {
	total := uint32(rpcnHeaderSize + len(body))
	buf := make([]byte, total)
	buf[0] = rpcnPktRequest
	binary.LittleEndian.PutUint16(buf[1:3], cmd)
	binary.LittleEndian.PutUint32(buf[3:7], total)
	binary.LittleEndian.PutUint64(buf[7:15], pktID)
	copy(buf[rpcnHeaderSize:], body)
	_, err := w.Write(buf)
	return err
}

func rpcnEncodeCStrings(parts ...string) ([]byte, error) {
	var b bytes.Buffer
	for _, s := range parts {
		if strings.IndexByte(s, 0) >= 0 {
			return nil, errors.New("invalid null byte in input")
		}
		b.WriteString(s)
		b.WriteByte(0)
	}
	return b.Bytes(), nil
}

func (s *Server) rpcnCall(ctx context.Context, cmd uint16, body []byte) (byte, []byte, error) {
	addr := s.cfg.RPCNAddr
	if addr == "" {
		return 0, nil, errors.New("rpcn portal disabled")
	}
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return 0, nil, errors.New("RPCN server misconfigured")
	}
	select {
	case s.rpcnWeb.dialSem <- struct{}{}:
		defer func() { <-s.rpcnWeb.dialSem }()
	default:
		return 0, nil, errors.New("server busy — retry in a moment")
	}

	serverName := s.cfg.RPCNTLSName
	if serverName == "" {
		serverName = host
	}
	callCtx, cancel := context.WithTimeout(ctx, 12*time.Second)
	defer cancel()

	rawDialer := &net.Dialer{Timeout: 5 * time.Second}
	tlsDialer := &tls.Dialer{
		NetDialer: rawDialer,
		Config: &tls.Config{
			MinVersion:         tls.VersionTLS12,
			ServerName:         serverName,
			InsecureSkipVerify: s.cfg.RPCNInsecureTLS,
		},
	}
	conn, err := tlsDialer.DialContext(callCtx, "tcp", addr)
	if err != nil {
		return 0, nil, errors.New("could not reach RPCN server")
	}
	defer conn.Close()
	if dl, ok := callCtx.Deadline(); ok {
		_ = conn.SetDeadline(dl)
	}
	stopWatch := context.AfterFunc(callCtx, func() { _ = conn.SetDeadline(time.Now()) })
	defer stopWatch()

	// Read ServerInfo banner (v34)
	pt, _, _, info, err := rpcnReadPacket(conn)
	if err != nil || pt != rpcnPktServerInfo || len(info) < 4 {
		return 0, nil, errors.New("invalid RPCN ServerInfo")
	}
	if binary.LittleEndian.Uint32(info[:4]) != rpcnProtoVersion {
		return 0, nil, errors.New("unsupported RPCN protocol version")
	}

	if err := rpcnWriteRequest(conn, cmd, 1, body); err != nil {
		return 0, nil, errors.New("failed sending RPCN request")
	}
	for range 8 {
		rt, _, rid, rep, err := rpcnReadPacket(conn)
		if err != nil {
			return 0, nil, errors.New("no reply from RPCN server")
		}
		if rt == rpcnPktReply && rid == 1 {
			if len(rep) < 1 {
				return 0, nil, errors.New("empty RPCN reply")
			}
			if cmd == rpcnCmdLogin && rep[0] == 0 {
				// Cleanly disconnect immediately so the user can launch ACV without LoginAlreadyLoggedIn.
				_ = rpcnWriteRequest(conn, rpcnCmdTerminate, 2, nil)
			}
			return rep[0], rep[1:], nil
		}
	}
	return 0, nil, errors.New("timed out waiting for RPCN reply")
}

type rpcnReader struct {
	b   []byte
	pos int
	err bool
}

func (r *rpcnReader) cstr() string {
	if r.err {
		return ""
	}
	idx := bytes.IndexByte(r.b[r.pos:], 0)
	if idx < 0 {
		r.err = true
		return ""
	}
	s := string(r.b[r.pos : r.pos+idx])
	r.pos += idx + 1
	return s
}
func (r *rpcnReader) u8() byte {
	if r.err || r.pos+1 > len(r.b) {
		r.err = true
		return 0
	}
	v := r.b[r.pos]
	r.pos++
	return v
}
func (r *rpcnReader) u32() uint32 {
	if r.err || r.pos+4 > len(r.b) {
		r.err = true
		return 0
	}
	v := binary.LittleEndian.Uint32(r.b[r.pos : r.pos+4])
	r.pos += 4
	return v
}
func (r *rpcnReader) i64() int64 {
	if r.err || r.pos+8 > len(r.b) {
		r.err = true
		return 0
	}
	v := int64(binary.LittleEndian.Uint64(r.b[r.pos : r.pos+8]))
	r.pos += 8
	return v
}
func (r *rpcnReader) skip(n int) {
	if r.err || n < 0 || r.pos+n > len(r.b) {
		r.err = true
		return
	}
	r.pos += n
}

func parseRPCNLoginProfile(username string, data []byte) (rpcnWebSession, error) {
	r := &rpcnReader{b: data}
	onlineName := r.cstr()
	_ = r.cstr() // avatar_url
	userID := r.i64()

	nf := r.u32()
	if nf > 256 {
		return rpcnWebSession{}, errors.New("bad friends count")
	}
	friends := make([]rpcnFriendView, 0, nf)
	for range nf {
		fn := r.cstr()
		online := r.u8() != 0
		r.skip(12) // pr_comm_id is fixed 12-byte array in RPCN v34
		title := r.cstr()
		status := r.cstr()
		_ = r.cstr() // pr_comment
		dlen := r.u32()
		if dlen > 65536 {
			r.err = true
			break
		}
		r.skip(int(dlen))
		if fn != "" {
			friends = append(friends, rpcnFriendView{
				Username: fn,
				Online:   online,
				Title:    title,
				Status:   status,
			})
		}
	}

	readNames := func() []string {
		n := r.u32()
		if n > 256 {
			r.err = true
			return nil
		}
		out := make([]string, 0, n)
		for range n {
			s := r.cstr()
			if s != "" {
				out = append(out, s)
			}
		}
		return out
	}
	reqSent := readNames()
	reqRecv := readNames()
	blocked := readNames()
	if r.err {
		return rpcnWebSession{}, errors.New("malformed RPCN login payload")
	}
	if onlineName == "" {
		onlineName = username
	}
	return rpcnWebSession{
		Username:     username,
		OnlineName:   onlineName,
		UserID:       userID,
		Friends:      friends,
		ReqSent:      reqSent,
		ReqReceived:  reqRecv,
		BlockedCount: len(blocked),
	}, nil
}

func validRPCNUsername(s string) bool {
	if len(s) < 3 || len(s) > 16 {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
			return false
		}
	}
	return true
}

func validRPCNEmail(s string) bool {
	if len(s) < 5 || len(s) > 128 {
		return false
	}
	for i := 0; i < len(s); i++ {
		if s[i] <= 0x20 || s[i] >= 0x7f {
			return false
		}
	}
	at := strings.IndexByte(s, '@')
	if at <= 0 || at+3 >= len(s) || strings.LastIndexByte(s, '@') != at {
		return false
	}
	dot := strings.IndexByte(s[at+1:], '.')
	return dot > 0 && at+1+dot+1 < len(s)
}

func validRPCNPassword(s string) bool {
	if len(s) < 4 || len(s) > 64 {
		return false
	}
	for i := 0; i < len(s); i++ {
		if s[i] < 0x20 || s[i] >= 0x7f {
			return false
		}
	}
	return true
}

func validRPCNToken(s string) bool {
	if len(s) > 64 {
		return false
	}
	for i := 0; i < len(s); i++ {
		if s[i] <= 0x20 || s[i] >= 0x7f {
			return false
		}
	}
	return true
}

func (s *Server) clientIPForRateLimit(r *http.Request) net.IP {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return nil
	}
	ip := net.ParseIP(host)
	if ip == nil || !s.isTrustedProxy(ip) {
		return ip
	}
	// Prefer proxy-overwritten X-Real-IP when present from a trusted proxy.
	if xri := strings.TrimSpace(r.Header.Get("X-Real-IP")); xri != "" {
		if parsed := net.ParseIP(xri); parsed != nil {
			return parsed
		}
	}
	// Otherwise walk X-Forwarded-For from RIGHT to LEFT and take the rightmost untrusted IP,
	// preventing attackers from spoofing leftmost X-Forwarded-For values.
	var chain []net.IP
	for _, hdr := range r.Header.Values("X-Forwarded-For") {
		for _, part := range strings.Split(hdr, ",") {
			if p := net.ParseIP(strings.TrimSpace(part)); p != nil {
				chain = append(chain, p)
			}
		}
	}
	for i := len(chain) - 1; i >= 0; i-- {
		if !s.isTrustedProxy(chain[i]) {
			return chain[i]
		}
	}
	return ip
}

func sameOriginPostAllowed(r *http.Request) bool {
	ct := strings.ToLower(strings.TrimSpace(r.Header.Get("Content-Type")))
	if !strings.HasPrefix(ct, "application/json") {
		return false
	}
	if sfs := strings.ToLower(strings.TrimSpace(r.Header.Get("Sec-Fetch-Site"))); sfs != "" && sfs != "same-origin" && sfs != "none" {
		return false
	}
	if origin := strings.TrimSpace(r.Header.Get("Origin")); origin != "" {
		u, err := url.Parse(origin)
		if err != nil || u.Host == "" || !strings.EqualFold(u.Host, r.Host) {
			return false
		}
	}
	return true
}

func (s *Server) registerRPCNWebRoutes(mux *http.ServeMux) {
	writeJSON := func(w http.ResponseWriter, code int, v any) {
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		w.WriteHeader(code)
		_ = json.NewEncoder(w).Encode(v)
	}
	isSecure := func(r *http.Request) bool {
		if r.TLS != nil {
			return true
		}
		host, _, err := net.SplitHostPort(r.RemoteAddr)
		if err == nil && s.isTrustedProxy(net.ParseIP(host)) {
			return strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https")
		}
		return false
	}
	decodeBody := func(w http.ResponseWriter, r *http.Request, dst any) bool {
		if r.Method != http.MethodPost {
			writeJSON(w, http.StatusMethodNotAllowed, map[string]any{"ok": false, "error": "Method not allowed"})
			return false
		}
		if !sameOriginPostAllowed(r) {
			writeJSON(w, http.StatusForbidden, map[string]any{"ok": false, "error": "Cross-origin or non-JSON request rejected"})
			return false
		}
		if s.cfg.RPCNAddr == "" {
			writeJSON(w, http.StatusServiceUnavailable, map[string]any{"ok": false, "error": "Web account portal is disabled on this node"})
			return false
		}
		ip := s.clientIPForRateLimit(r)
		if ip == nil || !s.rpcnWeb.allowAuth(s.key(ip)) {
			writeJSON(w, http.StatusTooManyRequests, map[string]any{"ok": false, "error": "Too many attempts — wait a minute and retry"})
			return false
		}
		r.Body = http.MaxBytesReader(w, r.Body, 4096)
		if err := json.NewDecoder(r.Body).Decode(dst); err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid JSON request"})
			return false
		}
		return true
	}

	mux.HandleFunc("/api/rpcn/me", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet {
			writeJSON(w, http.StatusMethodNotAllowed, map[string]any{"ok": false})
			return
		}
		enabled := s.cfg.RPCNAddr != ""
		c, err := r.Cookie(rpcnSessionCookie)
		if err != nil || !enabled {
			writeJSON(w, http.StatusOK, map[string]any{"enabled": enabled, "authenticated": false})
			return
		}
		sess, ok := s.rpcnWeb.getSession(c.Value)
		if !ok {
			writeJSON(w, http.StatusOK, map[string]any{"enabled": enabled, "authenticated": false})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"enabled": true, "authenticated": true, "account": sess})
	})

	mux.HandleFunc("/api/rpcn/register", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Username string `json:"username"`
			Email    string `json:"email"`
			Password string `json:"password"`
		}
		if !decodeBody(w, r, &req) {
			return
		}
		req.Username = strings.TrimSpace(req.Username)
		req.Email = strings.TrimSpace(req.Email)
		if !validRPCNUsername(req.Username) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Username must be 3–16 chars [A-Za-z0-9_-]"})
			return
		}
		if !validRPCNEmail(req.Email) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Enter a valid email address"})
			return
		}
		if !validRPCNPassword(req.Password) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Password must be 4–64 printable ASCII characters"})
			return
		}
		if !s.rpcnWeb.allowUser(req.Username) {
			writeJSON(w, http.StatusTooManyRequests, map[string]any{"ok": false, "error": "Too many attempts for this account — wait a minute"})
			return
		}
		body, err := rpcnEncodeCStrings(req.Username, req.Password, req.Username, "https://overed.link/avatar.png", req.Email)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid characters in request"})
			return
		}
		code, _, err := s.rpcnCall(r.Context(), rpcnCmdCreate, body)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"ok":      true,
			"message": "Account created! Check your inbox for your first-time verification code, then sign in.",
		})
	})

	mux.HandleFunc("/api/rpcn/login", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Username string `json:"username"`
			Password string `json:"password"`
			Token    string `json:"token"`
		}
		if !decodeBody(w, r, &req) {
			return
		}
		req.Username = strings.TrimSpace(req.Username)
		req.Token = strings.TrimSpace(req.Token)
		if !validRPCNUsername(req.Username) || !validRPCNPassword(req.Password) || !validRPCNToken(req.Token) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid username, password, or code format"})
			return
		}
		if !s.rpcnWeb.allowUser(req.Username) {
			writeJSON(w, http.StatusTooManyRequests, map[string]any{"ok": false, "error": "Too many sign-in attempts — wait a minute"})
			return
		}
		body, err := rpcnEncodeCStrings(req.Username, req.Password, req.Token)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid characters in request"})
			return
		}
		code, rep, err := s.rpcnCall(r.Context(), rpcnCmdLogin, body)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			if code == 9 {
				writeJSON(w, http.StatusUnauthorized, map[string]any{
					"ok":         false,
					"need_token": true,
					"error":      rpcnErrorText(code),
				})
				return
			}
			writeJSON(w, http.StatusUnauthorized, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		sess, err := parseRPCNLoginProfile(req.Username, rep)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": "Failed reading account profile"})
			return
		}
		oldTok := ""
		if c, cerr := r.Cookie(rpcnSessionCookie); cerr == nil {
			oldTok = c.Value
		}
		tok, err := s.rpcnWeb.putSession(sess, oldTok)
		if err != nil {
			writeJSON(w, http.StatusInternalServerError, map[string]any{"ok": false, "error": "Session error"})
			return
		}
		http.SetCookie(w, &http.Cookie{
			Name:     rpcnSessionCookie,
			Value:    tok,
			Path:     "/",
			HttpOnly: true,
			Secure:   isSecure(r),
			SameSite: http.SameSiteStrictMode,
			MaxAge:   int(rpcnSessionTTL.Seconds()),
		})
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "account": sess})
	})

	mux.HandleFunc("/api/rpcn/logout", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodPost {
			writeJSON(w, http.StatusMethodNotAllowed, map[string]any{"ok": false})
			return
		}
		if !sameOriginPostAllowed(r) {
			writeJSON(w, http.StatusForbidden, map[string]any{"ok": false, "error": "Cross-origin or non-JSON request rejected"})
			return
		}
		if c, err := r.Cookie(rpcnSessionCookie); err == nil {
			s.rpcnWeb.deleteSession(c.Value)
		}
		http.SetCookie(w, &http.Cookie{
			Name:     rpcnSessionCookie,
			Value:    "",
			Path:     "/",
			HttpOnly: true,
			Secure:   isSecure(r),
			SameSite: http.SameSiteStrictMode,
			MaxAge:   -1,
		})
		writeJSON(w, http.StatusOK, map[string]any{"ok": true})
	})

	mux.HandleFunc("/api/rpcn/resend-token", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Username string `json:"username"`
			Password string `json:"password"`
		}
		if !decodeBody(w, r, &req) {
			return
		}
		req.Username = strings.TrimSpace(req.Username)
		if !validRPCNUsername(req.Username) || !validRPCNPassword(req.Password) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Enter your username and password"})
			return
		}
		if !s.rpcnWeb.allowUser(req.Username) {
			writeJSON(w, http.StatusTooManyRequests, map[string]any{"ok": false, "error": "Too many attempts — wait a minute"})
			return
		}
		body, err := rpcnEncodeCStrings(req.Username, req.Password)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid characters in request"})
			return
		}
		code, _, err := s.rpcnCall(r.Context(), rpcnCmdSendToken, body)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Verification code resent to your account email."})
	})

	mux.HandleFunc("/api/rpcn/send-reset", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Username string `json:"username"`
			Email    string `json:"email"`
		}
		if !decodeBody(w, r, &req) {
			return
		}
		req.Username = strings.TrimSpace(req.Username)
		req.Email = strings.TrimSpace(req.Email)
		if !validRPCNUsername(req.Username) || !validRPCNEmail(req.Email) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Enter your username and account email"})
			return
		}
		if !s.rpcnWeb.allowUser(req.Username) {
			writeJSON(w, http.StatusTooManyRequests, map[string]any{"ok": false, "error": "Too many attempts — wait a minute"})
			return
		}
		body, err := rpcnEncodeCStrings(req.Username, req.Email)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid characters in request"})
			return
		}
		code, _, err := s.rpcnCall(r.Context(), rpcnCmdSendReset, body)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		// Rate-limit/email-delivery failures stay visible; suppress account/email existence oracle.
		if code == 4 || code == 25 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"ok":      true,
			"message": "If an account matches that username and email, a reset code has been sent.",
		})
	})

	mux.HandleFunc("/api/rpcn/reset-password", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Username    string `json:"username"`
			Token       string `json:"token"`
			NewPassword string `json:"new_password"`
		}
		if !decodeBody(w, r, &req) {
			return
		}
		req.Username = strings.TrimSpace(req.Username)
		req.Token = strings.TrimSpace(req.Token)
		if !validRPCNUsername(req.Username) || req.Token == "" || !validRPCNToken(req.Token) || !validRPCNPassword(req.NewPassword) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Enter username, emailed reset code, and new password (4–64 chars)"})
			return
		}
		if !s.rpcnWeb.allowUser(req.Username) {
			writeJSON(w, http.StatusTooManyRequests, map[string]any{"ok": false, "error": "Too many attempts — wait a minute"})
			return
		}
		body, err := rpcnEncodeCStrings(req.Username, req.Token, req.NewPassword)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid characters in request"})
			return
		}
		code, _, err := s.rpcnCall(r.Context(), rpcnCmdResetPass, body)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		// Revoke all active web sessions for this user after password reset.
		s.rpcnWeb.deleteUserSessions(req.Username)
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Password updated! You can now sign in with your new password."})
	})

	mux.HandleFunc("/api/rpcn/delete", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Username string `json:"username"`
			Password string `json:"password"`
		}
		if !decodeBody(w, r, &req) {
			return
		}
		c, err := r.Cookie(rpcnSessionCookie)
		if err != nil {
			writeJSON(w, http.StatusUnauthorized, map[string]any{"ok": false, "error": "Sign in first to delete your account"})
			return
		}
		sess, ok := s.rpcnWeb.getSession(c.Value)
		if !ok {
			writeJSON(w, http.StatusUnauthorized, map[string]any{"ok": false, "error": "Session expired — sign in again"})
			return
		}
		req.Username = strings.TrimSpace(req.Username)
		if !strings.EqualFold(req.Username, sess.Username) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Username does not match signed-in account"})
			return
		}
		if !validRPCNUsername(req.Username) || !validRPCNPassword(req.Password) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Enter your password to confirm deletion"})
			return
		}
		body, err := rpcnEncodeCStrings(sess.Username, req.Password)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid characters in request"})
			return
		}
		code, _, err := s.rpcnCall(r.Context(), rpcnCmdDelete, body)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		s.rpcnWeb.deleteUserSessions(sess.Username)
		http.SetCookie(w, &http.Cookie{
			Name:     rpcnSessionCookie,
			Value:    "",
			Path:     "/",
			HttpOnly: true,
			Secure:   isSecure(r),
			SameSite: http.SameSiteStrictMode,
			MaxAge:   -1,
		})
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Account permanently deleted."})
	})
}
