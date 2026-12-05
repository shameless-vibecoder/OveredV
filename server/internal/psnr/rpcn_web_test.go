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

	// 2 friends: one online with non-empty 12-byte comm_id + presence data, one offline with zero 12-byte comm_id
	writeU32(2)
	writeCStr("ChiefACV")
	b.WriteByte(1)
	b.Write([]byte("NPWR02551_00")) // exactly 12 bytes, no NUL
	writeCStr("ARMORED CORE V")
	writeCStr("Free Battle")
	writeCStr("Ready")
	writeU32(4)
	b.Write([]byte{1, 2, 3, 4})

	writeCStr("Rosary")
	b.WriteByte(0)
	b.Write(make([]byte, 12)) // 12 zero bytes — tests fixed-size skip vs broken cstr
	writeCStr("")
	writeCStr("")
	writeCStr("")
	writeU32(0)

	// sent requests
	writeU32(1)
	writeCStr("Fran")
	// received requests
	writeU32(1)
	writeCStr("RD_Pilot")
	// blocked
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

func TestRPCNWebPortalFlow(t *testing.T) {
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
		req.RemoteAddr = "127.0.0.1:45678"
		req.Header.Set("X-Forwarded-Proto", "https")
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

	// 1. Unauthenticated /api/rpcn/me
	rec := doReq("GET", "/api/rpcn/me", nil, nil, "203.0.113.10")
	if rec.Code != http.StatusOK {
		t.Fatalf("me status = %d", rec.Code)
	}
	var me map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &me); err != nil {
		t.Fatal(err)
	}
	if me["enabled"] != true || me["authenticated"] != false {
		t.Fatalf("unexpected me response: %#v", me)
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

	// 3. Bad password login -> 401
	rec = doReq("POST", "/api/rpcn/login", map[string]string{
		"username": "RavenOne",
		"password": "wrongpass",
	}, nil, "203.0.113.10")
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 on wrongpass, got %d", rec.Code)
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

	// Verify /api/rpcn/me returns parsed friends (including 12-byte zero comm_id friend!)
	rec = doReq("GET", "/api/rpcn/me", nil, sessCookie, "203.0.113.10")
	if rec.Code != http.StatusOK {
		t.Fatalf("me auth status = %d", rec.Code)
	}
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
	if authMe.Account.Friends[0].Username != "ChiefACV" || !authMe.Account.Friends[0].Online || authMe.Account.Friends[0].Title != "ARMORED CORE V" {
		t.Fatalf("bad friend[0]: %#v", authMe.Account.Friends[0])
	}
	if authMe.Account.Friends[1].Username != "Rosary" || authMe.Account.Friends[1].Online {
		t.Fatalf("bad friend[1]: %#v", authMe.Account.Friends[1])
	}
	if len(authMe.Account.ReqSent) != 1 || authMe.Account.ReqSent[0] != "Fran" || len(authMe.Account.ReqReceived) != 1 || authMe.Account.ReqReceived[0] != "RD_Pilot" || authMe.Account.BlockedCount != 1 {
		t.Fatalf("bad requests/blocked: %#v", authMe.Account)
	}

	// Ensure Terminate was sent right after login so web login never blocks in-game login
	time.Sleep(20 * time.Millisecond)
	fake.mu.Lock()
	term := fake.terminated
	fake.mu.Unlock()
	if !term {
		t.Fatal("expected web login to send RPCN_CMD_TERMINATE immediately after login")
	}

	// 5. Resend token, send reset, reset password
	for _, tc := range []struct {
		path string
		body map[string]string
	}{
		{"/api/rpcn/resend-token", map[string]string{"username": "RavenOne", "password": "secret-password"}},
		{"/api/rpcn/send-reset", map[string]string{"username": "RavenOne", "email": "raven@example.com"}},
		{"/api/rpcn/reset-password", map[string]string{"username": "RavenOne", "token": "RST99", "new_password": "new-password"}},
	} {
		rec = doReq("POST", tc.path, tc.body, nil, "203.0.113.11")
		if rec.Code != http.StatusOK {
			t.Fatalf("%s failed: %d %s", tc.path, rec.Code, rec.Body.String())
		}
	}

	// 6. Delete requires matching session cookie
	rec = doReq("POST", "/api/rpcn/delete", map[string]string{"username": "RavenOne", "password": "new-password"}, nil, "203.0.113.12")
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 for unauthenticated delete, got %d", rec.Code)
	}
	rec = doReq("POST", "/api/rpcn/delete", map[string]string{"username": "OtherGuy", "password": "new-password"}, sessCookie, "203.0.113.12")
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("expected 400 for mismatched delete username, got %d", rec.Code)
	}
	rec = doReq("POST", "/api/rpcn/delete", map[string]string{"username": "RavenOne", "password": "new-password"}, sessCookie, "203.0.113.12")
	if rec.Code != http.StatusOK {
		t.Fatalf("delete failed: %d %s", rec.Code, rec.Body.String())
	}
	// Session must now be invalidated
	rec = doReq("GET", "/api/rpcn/me", nil, sessCookie, "203.0.113.12")
	_ = json.Unmarshal(rec.Body.Bytes(), &authMe)
	if authMe.Authenticated {
		t.Fatal("expected session invalidated after delete")
	}

	// 7. Per-IP rate limit via X-Forwarded-For behind loopback proxy
	for i := range 12 {
		rec = doReq("POST", "/api/rpcn/login", map[string]string{"username": "RavenOne", "password": "wrongpass"}, nil, "203.0.113.99")
		if rec.Code != http.StatusUnauthorized {
			t.Fatalf("attempt %d expected 401, got %d", i+1, rec.Code)
		}
	}
	rec = doReq("POST", "/api/rpcn/login", map[string]string{"username": "RavenOne", "password": "wrongpass"}, nil, "203.0.113.99")
	if rec.Code != http.StatusTooManyRequests {
		t.Fatalf("13th attempt expected 429, got %d", rec.Code)
	}
	// Different forwarded IP still allowed
	rec = doReq("POST", "/api/rpcn/login", map[string]string{"username": "RavenOne", "password": "wrongpass"}, nil, "203.0.113.100")
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("separate client IP expected 401, got %d", rec.Code)
	}
}
