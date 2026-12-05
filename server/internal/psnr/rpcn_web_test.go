// SPDX-License-Identifier: MIT
package psnr

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/binary"
	"encoding/json"
	"math/big"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"
)

type fakeRPCNServer struct {
	ln         net.Listener
	mu         sync.Mutex
	seenCmds   []uint16
	terminated bool
}

func startFakeRPCN(t *testing.T) *fakeRPCNServer {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	tmpl := &x509.Certificate{
		SerialNumber: big.NewInt(1),
		Subject:      pkix.Name{CommonName: "127.0.0.1"},
		NotBefore:    time.Now().Add(-time.Hour),
		NotAfter:     time.Now().Add(time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		IPAddresses:  []net.IP{net.ParseIP("127.0.0.1")},
	}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &key.PublicKey, key)
	if err != nil {
		t.Fatal(err)
	}
	tlsCfg := &tls.Config{
		Certificates: []tls.Certificate{{Certificate: [][]byte{der}, PrivateKey: key}},
	}
	ln, err := tls.Listen("tcp", "127.0.0.1:0", tlsCfg)
	if err != nil {
		t.Fatal(err)
	}
	srv := &fakeRPCNServer{ln: ln}
	go srv.serve()
	t.Cleanup(func() { _ = ln.Close() })
	return srv
}

func writeFakePacket(conn net.Conn, pktType byte, cmd uint16, pktID uint64, payload []byte) error {
	total := uint32(rpcnHeaderSize + len(payload))
	buf := make([]byte, total)
	buf[0] = pktType
	binary.LittleEndian.PutUint16(buf[1:3], cmd)
	binary.LittleEndian.PutUint32(buf[3:7], total)
	binary.LittleEndian.PutUint64(buf[7:15], pktID)
	copy(buf[rpcnHeaderSize:], payload)
	_, err := conn.Write(buf)
	return err
}

func buildFakeLoginPayload() []byte {
	var b bytes.Buffer
	writeCStr := func(s string) {
		b.WriteString(s)
		b.WriteByte(0)
	}
	writeU32 := func(v uint32) {
		var tmp [4]byte
		binary.LittleEndian.PutUint32(tmp[:], v)
		b.Write(tmp[:])
	}
	writeI64 := func(v int64) {
		var tmp [8]byte
		binary.LittleEndian.PutUint64(tmp[:], uint64(v))
		b.Write(tmp[:])
	}

	b.WriteByte(0) // error = NO_ERROR
	writeCStr("RavenOne")
	writeCStr("https://overed.link/avatar.png")
	writeI64(42)

	writeU32(2)
	writeCStr("ChiefACV")
	b.WriteByte(1)
	b.Write([]byte("NPWR02551_00")) // fixed 12 bytes
	writeCStr("ARMORED CORE V")
	writeCStr("Free Battle")
	writeCStr("Ready")
	writeU32(4)
	b.Write([]byte{1, 2, 3, 4})

	writeCStr("Rosary")
	b.WriteByte(0)
	b.Write(make([]byte, 12))
	writeCStr("")
	writeCStr("")
	writeCStr("")
	writeU32(0)

	writeU32(1)
	writeCStr("Fran")
	writeU32(1)
	writeCStr("RD_Pilot")
	writeU32(1)
	writeCStr("Spammer")

	return b.Bytes()
}

func (f *fakeRPCNServer) serve() {
	for {
		conn, err := f.ln.Accept()
		if err != nil {
			return
		}
		go func(c net.Conn) {
			defer c.Close()
			_ = c.SetDeadline(time.Now().Add(5 * time.Second))
			var ver [4]byte
			binary.LittleEndian.PutUint32(ver[:], rpcnProtoVersion)
			if err := writeFakePacket(c, rpcnPktServerInfo, 0, 0, ver[:]); err != nil {
				return
			}
			for {
				pt, cmd, id, payload, err := rpcnReadPacket(c)
				if err != nil || pt != rpcnPktRequest {
					return
				}
				f.mu.Lock()
				f.seenCmds = append(f.seenCmds, cmd)
				if cmd == rpcnCmdTerminate {
					f.terminated = true
				}
				f.mu.Unlock()

				switch cmd {
				case rpcnCmdTerminate:
					return
				case rpcnCmdCreate, rpcnCmdSendToken, rpcnCmdSendReset, rpcnCmdResetPass, rpcnCmdDelete:
					if len(payload) < 4 {
						_ = writeFakePacket(c, rpcnPktReply, cmd, id, []byte{1})
					} else {
						_ = writeFakePacket(c, rpcnPktReply, cmd, id, []byte{0})
					}
				case rpcnCmdLogin:
					if bytes.Contains(payload, []byte("wrongpass")) {
						_ = writeFakePacket(c, rpcnPktReply, cmd, id, []byte{8})
					} else if bytes.Contains(payload, []byte("needcode")) {
						_ = writeFakePacket(c, rpcnPktReply, cmd, id, []byte{9})
					} else {
						_ = writeFakePacket(c, rpcnPktReply, cmd, id, buildFakeLoginPayload())
					}
				default:
					_ = writeFakePacket(c, rpcnPktReply, cmd, id, []byte{2})
				}
			}
		}(conn)
	}
}

func TestRPCNWebPortalFlowAndSecurity(t *testing.T) {
	fake := startFakeRPCN(t)
	cfg := DefaultConfig()
	cfg.RPCNAddr = fake.ln.Addr().String()
	cfg.RPCNInsecureTLS = true
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	h := s.Handler()

	doReq := func(method, path string, body any, cookie *http.Cookie, xff string) *httptest.ResponseRecorder {
		var rdr bytes.Buffer
		if body != nil {
			_ = json.NewEncoder(&rdr).Encode(body)
		}
		req := httptest.NewRequest(method, path, &rdr)
		req.Host = "overed.link"
		req.RemoteAddr = "127.0.0.1:45678"
		req.Header.Set("X-Forwarded-Proto", "https")
		if method == http.MethodPost {
			req.Header.Set("Content-Type", "application/json")
			req.Header.Set("Origin", "https://overed.link")
			req.Header.Set("Sec-Fetch-Site", "same-origin")
		}
		if xff != "" {
			req.Header.Set("X-Forwarded-For", xff)
		}
		if cookie != nil {
			req.AddCookie(cookie)
		}
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec
	}

	// 0. CSRF defenses: cross-origin Origin or text/plain Content-Type must be 403
	{
		req := httptest.NewRequest(http.MethodPost, "/api/rpcn/login", bytes.NewBufferString(`{"username":"RavenOne","password":"secret-password"}`))
		req.Host = "overed.link"
		req.RemoteAddr = "127.0.0.1:45678"
		req.Header.Set("Content-Type", "text/plain")
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		if rec.Code != http.StatusForbidden {
			t.Fatalf("expected 403 on text/plain CSRF POST, got %d", rec.Code)
		}
	}
	{
		req := httptest.NewRequest(http.MethodPost, "/api/rpcn/logout", bytes.NewBufferString(`{}`))
		req.Host = "overed.link"
		req.RemoteAddr = "127.0.0.1:45678"
		req.Header.Set("Content-Type", "application/json")
		req.Header.Set("Origin", "https://evil.example")
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		if rec.Code != http.StatusForbidden {
			t.Fatalf("expected 403 on cross-origin Origin POST, got %d", rec.Code)
		}
	}

	// 1. Unauthenticated /api/rpcn/me + strict CSP check
	rec := doReq("GET", "/api/rpcn/me", nil, nil, "203.0.113.10")
	if rec.Code != http.StatusOK {
		t.Fatalf("me status = %d", rec.Code)
	}
	if csp := rec.Header().Get("Content-Security-Policy"); !bytes.Contains([]byte(csp), []byte("script-src 'self'")) {
		t.Fatalf("expected strict script-src 'self' CSP, got %q", csp)
	}

	// 2. Register
	rec = doReq("POST", "/api/rpcn/register", map[string]string{
		"username": "RavenOne",
		"email":    "raven@example.com",
		"password": "secret-password",
	}, nil, "203.0.113.10")
	if rec.Code != http.StatusOK {
		t.Fatalf("register failed: %d %s", rec.Code, rec.Body.String())
	}

	// 3. First-login missing verification code -> 401 with need_token=true
	rec = doReq("POST", "/api/rpcn/login", map[string]string{
		"username": "RavenOne",
		"password": "needcode",
	}, nil, "203.0.113.10")
	if rec.Code != http.StatusUnauthorized || !bytes.Contains(rec.Body.Bytes(), []byte(`"need_token":true`)) {
		t.Fatalf("expected 401 need_token=true, got %d %s", rec.Code, rec.Body.String())
	}

	// 4. Good login -> 200 + HttpOnly Secure SameSite=Strict cookie + full profile parsing
	rec = doReq("POST", "/api/rpcn/login", map[string]string{
		"username": "RavenOne",
		"password": "secret-password",
		"token":    "ABC123",
	}, nil, "203.0.113.10")
	if rec.Code != http.StatusOK {
		t.Fatalf("login failed: %d %s", rec.Code, rec.Body.String())
	}
	var sessCookie *http.Cookie
	for _, c := range rec.Result().Cookies() {
		if c.Name == rpcnSessionCookie {
			sessCookie = c
		}
	}
	if sessCookie == nil || !sessCookie.HttpOnly || !sessCookie.Secure || sessCookie.SameSite != http.SameSiteStrictMode {
		t.Fatalf("bad session cookie: %#v", sessCookie)
	}

	rec = doReq("GET", "/api/rpcn/me", nil, sessCookie, "203.0.113.10")
	var authMe struct {
		Authenticated bool           `json:"authenticated"`
		Account       rpcnWebSession `json:"account"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &authMe); err != nil {
		t.Fatal(err)
	}
	if !authMe.Authenticated || authMe.Account.UserID != 42 || len(authMe.Account.Friends) != 2 {
		t.Fatalf("bad parsed account: %#v", authMe)
	}
	if authMe.Account.Friends[0].Username != "ChiefACV" || !authMe.Account.Friends[0].Online || authMe.Account.Friends[1].Username != "Rosary" {
		t.Fatalf("bad friends: %#v", authMe.Account.Friends)
	}

	time.Sleep(20 * time.Millisecond)
	fake.mu.Lock()
	term := fake.terminated
	fake.mu.Unlock()
	if !term {
		t.Fatal("expected web login to send RPCN_CMD_TERMINATE immediately after login")
	}

	// 5. Password reset must invalidate existing web sessions for that user
	rec = doReq("POST", "/api/rpcn/reset-password", map[string]string{
		"username": "RavenOne", "token": "RST99", "new_password": "new-password",
	}, nil, "203.0.113.11")
	if rec.Code != http.StatusOK {
		t.Fatalf("reset-password failed: %d %s", rec.Code, rec.Body.String())
	}
	rec = doReq("GET", "/api/rpcn/me", nil, sessCookie, "203.0.113.11")
	_ = json.Unmarshal(rec.Body.Bytes(), &authMe)
	if authMe.Authenticated {
		t.Fatal("expected session invalidated after password reset")
	}

	// 6. Re-login and delete requires matching session cookie
	rec = doReq("POST", "/api/rpcn/login", map[string]string{
		"username": "RavenOne", "password": "new-password",
	}, nil, "203.0.113.12")
	for _, c := range rec.Result().Cookies() {
		if c.Name == rpcnSessionCookie {
			sessCookie = c
		}
	}
	rec = doReq("POST", "/api/rpcn/delete", map[string]string{"username": "RavenOne", "password": "new-password"}, nil, "203.0.113.12")
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 for unauthenticated delete, got %d", rec.Code)
	}
	rec = doReq("POST", "/api/rpcn/delete", map[string]string{"username": "RavenOne", "password": "new-password"}, sessCookie, "203.0.113.12")
	if rec.Code != http.StatusOK {
		t.Fatalf("delete failed: %d %s", rec.Code, rec.Body.String())
	}

	// 7. Spoofed leftmost X-Forwarded-For must NOT bypass rate limit (uses rightmost untrusted IP!)
	for i := range 12 {
		spoof := "198.51.100." + string(rune('1'+i%9)) + ", 203.0.113.99"
		rec = doReq("POST", "/api/rpcn/login", map[string]string{"username": "Pilot" + string(rune('A'+i)), "password": "wrongpass"}, nil, spoof)
		if rec.Code != http.StatusUnauthorized {
			t.Fatalf("attempt %d expected 401, got %d", i+1, rec.Code)
		}
	}
	rec = doReq("POST", "/api/rpcn/login", map[string]string{"username": "PilotZ", "password": "wrongpass"}, nil, "198.51.100.77, 203.0.113.99")
	if rec.Code != http.StatusTooManyRequests {
		t.Fatalf("13th attempt with spoofed leftmost XFF expected 429, got %d", rec.Code)
	}
}

func TestUnifiedMapMergesOveredAndUnranked(t *testing.T) {
	// Fake loopback RPCN map_peers endpoint returning 2 connected OVERED IPs
	peersSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = json.NewEncoder(w).Encode(map[string]any{
			"peers": []string{"203.0.113.5", "198.51.100.9"},
		})
	}))
	defer peersSrv.Close()

	geoFile := filepath.Join(t.TempDir(), "geo.csv")
	if err := os.WriteFile(geoFile, []byte("203.0.113.0/24,North America,34.0,-118.0\n198.51.100.0/24,Japan,35.6,139.7\n"), 0600); err != nil {
		t.Fatal(err)
	}
	cfg := DefaultConfig()
	cfg.GeoIPCSV = geoFile
	cfg.RPCNPeersURL = peersSrv.URL
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	// Inject 1 Unranked user in North America
	s.mu.Lock()
	s.users[1] = &client{id: 1, name: "UnrankedPilot", region: s.locate(net.ParseIP("203.0.113.42"))}
	s.mu.Unlock()

	// 1. Default /api/map stays strict v1 schema for shipped OveredV launchers while still summing OVERED + UNRANKED.
	recV1 := httptest.NewRecorder()
	reqV1 := httptest.NewRequest(http.MethodGet, "/api/map", nil)
	reqV1.RemoteAddr = "127.0.0.1:44444"
	s.Handler().ServeHTTP(recV1, reqV1)
	if recV1.Code != http.StatusOK {
		t.Fatalf("/api/map status = %d", recV1.Code)
	}
	var rawV1 map[string]any
	if err := json.Unmarshal(recV1.Body.Bytes(), &rawV1); err != nil {
		t.Fatal(err)
	}
	if _, hasExtra := rawV1["overed_pilots"]; hasExtra {
		t.Fatalf("/api/map v1 must not include extra keys (breaks strict launcher parser): %s", recV1.Body.String())
	}
	if rawV1["total_pilots"] != float64(3) {
		t.Fatalf("/api/map v1 expected merged total_pilots=3, got %v", rawV1["total_pilots"])
	}

	// 2. /api/map?v=2 includes per-network OVERED vs UNRANKED counts for overed.link.
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "/api/map?v=2", nil)
	req.RemoteAddr = "127.0.0.1:44444"
	s.Handler().ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("/api/map?v=2 status = %d", rec.Code)
	}
	var mp mapStatus
	if err := json.Unmarshal(rec.Body.Bytes(), &mp); err != nil {
		t.Fatal(err)
	}
	if mp.TotalPilots != 3 || mp.OveredPilots != 2 || mp.UnrankedPilots != 1 {
		t.Fatalf("unexpected unified totals: %+v", mp)
	}
	if len(mp.Regions) != 2 {
		t.Fatalf("expected 2 merged regions, got %+v", mp.Regions)
	}
	foundNA := false
	for _, r := range mp.Regions {
		if r.Region == "North America" {
			foundNA = true
			if r.Pilots != 2 || r.OveredPilots != 1 || r.UnrankedPilots != 1 {
				t.Fatalf("North America region did not merge OVERED+UNRANKED: %+v", r)
			}
		}
	}
	if !foundNA {
		t.Fatalf("missing North America in regions: %+v", mp.Regions)
	}
}
