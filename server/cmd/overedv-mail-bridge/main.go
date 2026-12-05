// SPDX-License-Identifier: MIT
// overedv-mail-bridge: Localhost-only ESMTP-to-Resend HTTPS bridge for self-hosted
// RipleyTom/rpcn servers. Rewrites upstream's hardcoded From/Subject headers to
// the self-hoster's verified domain (e.g. OveredV <noreply@overed.link>) and
// delivers via Resend HTTPS API (works even when outbound TCP 25 is blocked).
package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto/subtle"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime"
	"mime/quotedprintable"
	"net"
	"net/http"
	"net/mail"
	"os"
	"os/signal"
	"strings"
	"sync"
	"syscall"
	"time"
)

type bridgeConfig struct {
	ListenAddr   string
	SMTPUser     string
	SMTPPass     string
	MailFrom     string
	BrandName    string
	ResendAPIKey string
	ResendURL    string
}

type emailPayload struct {
	From    string   `json:"from"`
	To      []string `json:"to"`
	Subject string   `json:"subject"`
	Text    string   `json:"text"`
}

type bridge struct {
	cfg    bridgeConfig
	client *http.Client
	sem    chan struct{}
}

func newBridge(cfg bridgeConfig) *bridge {
	if cfg.ListenAddr == "" {
		cfg.ListenAddr = "127.0.0.1:2525"
	}
	if cfg.BrandName == "" {
		cfg.BrandName = "OveredV (OVERED)"
	}
	if cfg.ResendURL == "" {
		cfg.ResendURL = "https://api.resend.com/emails"
	}
	return &bridge{
		cfg:    cfg,
		client: &http.Client{Timeout: 10 * time.Second},
		sem:    make(chan struct{}, 16),
	}
}

func parseAuthPlain(b64 string) (user, pass string, ok bool) {
	raw, err := base64.StdEncoding.DecodeString(strings.TrimSpace(b64))
	if err != nil || len(raw) > 512 {
		return "", "", false
	}
	parts := bytes.Split(raw, []byte{0})
	if len(parts) != 3 {
		return "", "", false
	}
	return string(parts[1]), string(parts[2]), true
}

func extractAddr(arg string) string {
	s := strings.TrimSpace(arg)
	if i := strings.IndexByte(s, '<'); i >= 0 {
		if j := strings.IndexByte(s[i+1:], '>'); j >= 0 {
			s = s[i+1 : i+1+j]
		}
	}
	s = strings.TrimSpace(s)
	if len(s) < 3 || len(s) > 254 || !strings.Contains(s, "@") || strings.ContainsAny(s, " \r\n\t") {
		return ""
	}
	return s
}

func rewriteMessage(raw []byte, brand string) (subject string, body string, err error) {
	msg, err := mail.ReadMessage(bytes.NewReader(raw))
	if err != nil {
		return "", "", err
	}
	dec := new(mime.WordDecoder)
	rawSubj := msg.Header.Get("Subject")
	if decoded, derr := dec.DecodeHeader(rawSubj); derr == nil && decoded != "" {
		subject = decoded
	} else {
		subject = rawSubj
	}
	subject = strings.TrimSpace(strings.ReplaceAll(subject, "RPCN", brand))
	if subject == "" {
		subject = brand + " Account Verification"
	}

	var r io.Reader = io.LimitReader(msg.Body, 128*1024)
	cte := strings.ToLower(strings.TrimSpace(msg.Header.Get("Content-Transfer-Encoding")))
	switch cte {
	case "quoted-printable":
		r = quotedprintable.NewReader(r)
	case "base64":
		r = base64.NewDecoder(base64.StdEncoding, r)
	}
	b, err := io.ReadAll(io.LimitReader(r, 128*1024))
	if err != nil {
		return "", "", err
	}
	text := strings.ReplaceAll(string(b), "\r\n", "\n")
	text = strings.TrimSpace(text)
	if text != "" {
		text += "\n\n--\nOveredV // Armored Core V Network (https://overed.link)\nServer: v.overed.link:31313 (OveredV RPCN)\nIf you did not request this email, you can safely ignore it.\n"
	}
	return subject, text, nil
}

func (b *bridge) sendResend(ctx context.Context, to []string, subject, text string) error {
	payload := emailPayload{
		From:    b.cfg.MailFrom,
		To:      to,
		Subject: subject,
		Text:    text,
	}
	jb, err := json.Marshal(payload)
	if err != nil {
		return err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, b.cfg.ResendURL, bytes.NewReader(jb))
	if err != nil {
		return err
	}
	req.Header.Set("Authorization", "Bearer "+b.cfg.ResendAPIKey)
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("User-Agent", "OveredV-MailBridge/1.0")
	resp, err := b.client.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	respBody, _ := io.ReadAll(io.LimitReader(resp.Body, 1024))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return fmt.Errorf("resend http %d: %s", resp.StatusCode, strings.TrimSpace(string(respBody)))
	}
	return nil
}

func (b *bridge) handleConn(ctx context.Context, conn net.Conn) {
	defer conn.Close()
	select {
	case b.sem <- struct{}{}:
		defer func() { <-b.sem }()
	default:
		_, _ = io.WriteString(conn, "421 4.7.0 Too many connections\r\n")
		return
	}

	writeLine := func(s string) bool {
		_ = conn.SetWriteDeadline(time.Now().Add(10 * time.Second))
		_, err := io.WriteString(conn, s+"\r\n")
		return err == nil
	}

	if !writeLine("220 overed.link ESMTP OveredV Mail Bridge") {
		return
	}
	reader := bufio.NewReaderSize(conn, 8192)
	authed := (b.cfg.SMTPUser == "" && b.cfg.SMTPPass == "")
	haveMailFrom := false
	var rcpts []string

	for {
		_ = conn.SetReadDeadline(time.Now().Add(15 * time.Second))
		line, err := reader.ReadString('\n')
		if err != nil {
			return
		}
		line = strings.TrimRight(line, "\r\n")
		upper := strings.ToUpper(line)

		switch {
		case strings.HasPrefix(upper, "EHLO "):
			if !writeLine("250-overed.link") ||
				!writeLine("250-SIZE 131072") ||
				!writeLine("250-8BITMIME") ||
				!writeLine("250 AUTH PLAIN") {
				return
			}
		case strings.HasPrefix(upper, "HELO "):
			if !writeLine("250 overed.link") {
				return
			}
		case strings.HasPrefix(upper, "AUTH PLAIN"):
			arg := strings.TrimSpace(line[len("AUTH PLAIN"):])
			if arg == "" {
				if !writeLine("334 ") {
					return
				}
				_ = conn.SetReadDeadline(time.Now().Add(15 * time.Second))
				next, rerr := reader.ReadString('\n')
				if rerr != nil {
					return
				}
				arg = strings.TrimSpace(next)
			}
			u, p, ok := parseAuthPlain(arg)
			uMatch := subtle.ConstantTimeCompare([]byte(u), []byte(b.cfg.SMTPUser)) == 1
			pMatch := subtle.ConstantTimeCompare([]byte(p), []byte(b.cfg.SMTPPass)) == 1
			if ok && uMatch && pMatch {
				authed = true
				if !writeLine("235 2.7.0 Authentication successful") {
					return
				}
			} else {
				if !writeLine("535 5.7.8 Authentication credentials invalid") {
					return
				}
			}
		case strings.HasPrefix(upper, "MAIL FROM:"):
			if !authed {
				if !writeLine("530 5.7.0 Authentication required") {
					return
				}
				continue
			}
			haveMailFrom = true
			rcpts = nil
			if !writeLine("250 2.1.0 OK") {
				return
			}
		case strings.HasPrefix(upper, "RCPT TO:"):
			if !authed || !haveMailFrom {
				if !writeLine("503 5.5.1 Bad sequence of commands") {
					return
				}
				continue
			}
			addr := extractAddr(line[len("RCPT TO:"):])
			if addr == "" || len(rcpts) >= 5 {
				if !writeLine("550 5.1.1 Invalid recipient") {
					return
				}
				continue
			}
			rcpts = append(rcpts, addr)
			if !writeLine("250 2.1.5 OK") {
				return
			}
		case upper == "DATA":
			if !authed || !haveMailFrom || len(rcpts) == 0 {
				if !writeLine("503 5.5.1 Bad sequence of commands") {
					return
				}
				continue
			}
			if !writeLine("354 End data with <CR><LF>.<CR><LF>") {
				return
			}
			var buf bytes.Buffer
			tooBig := false
			for {
				_ = conn.SetReadDeadline(time.Now().Add(15 * time.Second))
				dl, derr := reader.ReadString('\n')
				if derr != nil {
					return
				}
				trimmed := strings.TrimRight(dl, "\r\n")
				if trimmed == "." {
					break
				}
				if strings.HasPrefix(trimmed, "..") {
					trimmed = trimmed[1:]
				}
				if buf.Len()+len(trimmed)+2 <= 131072 {
					buf.WriteString(trimmed)
					buf.WriteString("\r\n")
				} else {
					tooBig = true
				}
			}
			if tooBig {
				if !writeLine("552 5.3.4 Message size exceeds limit") {
					return
				}
				haveMailFrom = false
				rcpts = nil
				continue
			}
			subj, body, rerr := rewriteMessage(buf.Bytes(), b.cfg.BrandName)
			if rerr != nil || body == "" {
				fmt.Fprintf(os.Stderr, "[mail-bridge] rejected malformed message\n")
				if !writeLine("554 5.6.0 Malformed message") {
					return
				}
			} else if serr := b.sendResend(ctx, rcpts, subj, body); serr != nil {
				fmt.Fprintf(os.Stderr, "[mail-bridge] delivery failed: %v\n", serr)
				if !writeLine("451 4.3.0 Temporary delivery error") {
					return
				}
			} else {
				fmt.Printf("[mail-bridge] delivered transactional email (recipients=%d)\n", len(rcpts))
				if !writeLine("250 2.0.0 OK queued via Resend") {
					return
				}
			}
			haveMailFrom = false
			rcpts = nil
		case upper == "RSET":
			haveMailFrom = false
			rcpts = nil
			if !writeLine("250 2.0.0 OK") {
				return
			}
		case upper == "NOOP":
			if !writeLine("250 2.0.0 OK") {
				return
			}
		case upper == "QUIT":
			_ = writeLine("221 2.0.0 Bye")
			return
		default:
			if !writeLine("502 5.5.1 Command not implemented") {
				return
			}
		}
	}
}

func run() error {
	cfg := bridgeConfig{
		ListenAddr:   os.Getenv("SMTP_LISTEN"),
		SMTPUser:     os.Getenv("SMTP_USER"),
		SMTPPass:     os.Getenv("SMTP_PASS"),
		MailFrom:     os.Getenv("MAIL_FROM"),
		BrandName:    os.Getenv("MAIL_BRAND"),
		ResendAPIKey: os.Getenv("RESEND_API_KEY"),
		ResendURL:    os.Getenv("RESEND_API_URL"),
	}
	if cfg.ListenAddr == "" {
		cfg.ListenAddr = "127.0.0.1:2525"
	}
	if cfg.MailFrom == "" {
		cfg.MailFrom = "OveredV <noreply@overed.link>"
	}
	if cfg.ResendAPIKey == "" {
		return errors.New("RESEND_API_KEY is required")
	}
	host, _, err := net.SplitHostPort(cfg.ListenAddr)
	if err != nil {
		return fmt.Errorf("invalid SMTP_LISTEN: %w", err)
	}
	if ip := net.ParseIP(host); ip == nil || !ip.IsLoopback() {
		return fmt.Errorf("refusing non-loopback SMTP_LISTEN=%q (localhost only)", cfg.ListenAddr)
	}

	b := newBridge(cfg)
	ln, err := net.Listen("tcp", cfg.ListenAddr)
	if err != nil {
		return err
	}
	defer ln.Close()

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	go func() {
		<-ctx.Done()
		ln.Close()
	}()

	fmt.Printf("overedv-mail-bridge listening on %s (from=%s)\n", cfg.ListenAddr, cfg.MailFrom)
	var wg sync.WaitGroup
	for {
		conn, aerr := ln.Accept()
		if aerr != nil {
			if ctx.Err() != nil {
				break
			}
			continue
		}
		wg.Add(1)
		go func(c net.Conn) {
			defer wg.Done()
			b.handleConn(ctx, c)
		}(conn)
	}
	wg.Wait()
	return nil
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "overedv-mail-bridge:", err)
		os.Exit(1)
	}
}
