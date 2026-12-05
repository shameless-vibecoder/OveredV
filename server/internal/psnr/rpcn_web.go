// SPDX-License-Identifier: MIT
package psnr

import (
	"bytes"
	"crypto/rand"
	"crypto/tls"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"strings"
	"sync"
	"time"
)

const (
	rpcnHeaderSize      = 15
	rpcnProtoVersion    = 34
	rpcnPktRequest      = 0
	rpcnPktReply        = 1
	rpcnPktServerInfo   = 3
	rpcnCmdLogin        = 0
	rpcnCmdTerminate    = 1
	rpcnCmdCreate       = 2
	rpcnCmdDelete       = 3
	rpcnCmdSendToken    = 4
	rpcnCmdSendReset    = 5
	rpcnCmdResetPass    = 6
	rpcnMaxPacketBytes  = 512 * 1024
	rpcnSessionCookie   = "overedv_session"
	rpcnSessionTTL      = 24 * time.Hour
	rpcnMaxWebSessions  = 4096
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
	ExpiresAt    time.Time        `json:"-"`
}

type rpcnAuthBucket struct {
	at    time.Time
	count int
}

type rpcnWebStore struct {
	mu       sync.Mutex
	sessions map[string]rpcnWebSession
	limits   map[[32]byte]*rpcnAuthBucket
}

func newRPCNWebStore() *rpcnWebStore {
	return &rpcnWebStore{
		sessions: make(map[string]rpcnWebSession),
		limits:   make(map[[32]byte]*rpcnAuthBucket),
	}
}

func (st *rpcnWebStore) allowAuth(key [32]byte) bool {
	st.mu.Lock()
	defer st.mu.Unlock()
	now := time.Now()
	if len(st.limits) > 4096 {
		for k, b := range st.limits {
			if now.Sub(b.at) > 2*time.Minute {
				delete(st.limits, k)
			}
		}
	}
	b := st.limits[key]
	if b == nil {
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

func (st *rpcnWebStore) putSession(sess rpcnWebSession) (string, error) {
	var raw [32]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return "", err
	}
	tok := hex.EncodeToString(raw[:])
	sess.ExpiresAt = time.Now().Add(rpcnSessionTTL)
	st.mu.Lock()
	defer st.mu.Unlock()
	now := time.Now()
	if len(st.sessions) >= rpcnMaxWebSessions {
		for k, v := range st.sessions {
			if now.After(v.ExpiresAt) {
				delete(st.sessions, k)
			}
		}
		if len(st.sessions) >= rpcnMaxWebSessions {
			return "", errors.New("session store full")
		}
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
	case 5:
		return "Invalid credentials or account not found"
	case 6:
		return "Account is currently signed in elsewhere"
	case 7:
		return "Account not found"
	case 8:
		return "Incorrect password"
	case 9:
		return "Invalid verification token (check your email)"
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

func rpcnEncodeCStrings(parts ...string) []byte {
	var b bytes.Buffer
	for _, s := range parts {
		b.WriteString(s)
		b.WriteByte(0)
	}
	return b.Bytes()
}

func (s *Server) rpcnCall(cmd uint16, body []byte) (byte, []byte, error) {
	addr := s.cfg.RPCNAddr
	if addr == "" {
		return 0, nil, errors.New("rpcn portal disabled")
	}
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return 0, nil, err
	}
	serverName := s.cfg.RPCNTLSName
	if serverName == "" {
		serverName = host
	}
	dialer := &net.Dialer{Timeout: 6 * time.Second}
	tlsCfg := &tls.Config{
		MinVersion:         tls.VersionTLS12,
		ServerName:         serverName,
		InsecureSkipVerify: s.cfg.RPCNInsecureTLS,
	}
	conn, err := tls.DialWithDialer(dialer, "tcp", addr, tlsCfg)
	if err != nil {
		return 0, nil, errors.New("could not reach RPCN server")
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(12 * time.Second))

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
	if len(s) < 5 || len(s) > 128 || strings.ContainsAny(s, " \t\r\n") {
		return false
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

func (s *Server) clientIPForRateLimit(r *http.Request) net.IP {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return nil
	}
	ip := net.ParseIP(host)
	if ip != nil && ip.IsLoopback() {
		if xff := strings.TrimSpace(r.Header.Get("X-Forwarded-For")); xff != "" {
			if comma := strings.IndexByte(xff, ','); comma >= 0 {
				xff = strings.TrimSpace(xff[:comma])
			}
			if parsed := net.ParseIP(xff); parsed != nil {
				return parsed
			}
		}
	}
	return ip
}

func (s *Server) registerRPCNWebRoutes(mux *http.ServeMux) {
	writeJSON := func(w http.ResponseWriter, code int, v any) {
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		w.WriteHeader(code)
		_ = json.NewEncoder(w).Encode(v)
	}
	decodeBody := func(w http.ResponseWriter, r *http.Request, dst any) bool {
		if r.Method != http.MethodPost {
			writeJSON(w, http.StatusMethodNotAllowed, map[string]any{"ok": false, "error": "Method not allowed"})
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
	isSecure := func(r *http.Request) bool {
		return r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https")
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
		body := rpcnEncodeCStrings(req.Username, req.Password, req.Username, "https://overed.link/avatar.png", req.Email)
		code, _, err := s.rpcnCall(rpcnCmdCreate, body)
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
			"message": "Account created! Check your inbox for your verification token, then sign in.",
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
		if !validRPCNUsername(req.Username) || !validRPCNPassword(req.Password) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Invalid username or password format"})
			return
		}
		body := rpcnEncodeCStrings(req.Username, req.Password, req.Token)
		code, rep, err := s.rpcnCall(rpcnCmdLogin, body)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusUnauthorized, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		sess, err := parseRPCNLoginProfile(req.Username, rep)
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": "Failed reading account profile"})
			return
		}
		tok, err := s.rpcnWeb.putSession(sess)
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
		code, _, err := s.rpcnCall(rpcnCmdSendToken, rpcnEncodeCStrings(req.Username, req.Password))
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Verification token resent to your account email."})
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
		code, _, err := s.rpcnCall(rpcnCmdSendReset, rpcnEncodeCStrings(req.Username, req.Email))
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Reset code sent! Check your email and enter the code below."})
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
		if !validRPCNUsername(req.Username) || req.Token == "" || !validRPCNPassword(req.NewPassword) {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": "Enter username, emailed reset code, and new password (4–64 chars)"})
			return
		}
		code, _, err := s.rpcnCall(rpcnCmdResetPass, rpcnEncodeCStrings(req.Username, req.Token, req.NewPassword))
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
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
		code, _, err := s.rpcnCall(rpcnCmdDelete, rpcnEncodeCStrings(sess.Username, req.Password))
		if err != nil {
			writeJSON(w, http.StatusBadGateway, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if code != 0 {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": rpcnErrorText(code)})
			return
		}
		s.rpcnWeb.deleteSession(c.Value)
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
