// SPDX-License-Identifier: MIT
package main

import (
	"context"
	"crypto/tls"
	"flag"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"os/signal"
	"overedv/server/internal/psnr"
	"syscall"
	"time"
)

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
func run() error {
	cfg := psnr.DefaultConfig()
	addr := flag.String("listen", ":36100", "TCP and UDP listen address")
	httpAddr := flag.String("http", "127.0.0.1:36101", "HTTP listen address (empty disables)")
	cert := flag.String("tls-cert", "", "PEM certificate")
	key := flag.String("tls-key", "", "PEM private key")
	flag.StringVar(&cfg.Name, "server-name", "OveredV", "public server name")
	flag.BoolVar(&cfg.RelayOnly, "relay-only", true, "publish synthetic endpoints")
	flag.BoolVar(&cfg.Unranked, "unranked", false, "disable ranked leaderboards and score recording (no-account mode)")
	flag.StringVar(&cfg.DataDir, "data-dir", "data", "atomic score storage")
	flag.StringVar(&cfg.GeoIPCSV, "geoip-csv", "", "optional coarse region CSV")
	flag.StringVar(&cfg.WebDir, "web-dir", "", "override embedded web files")
	flag.IntVar(&cfg.MaxConnections, "max-connections", 512, "global TCP connection cap")
	flag.IntVar(&cfg.ConnectionsPerIP, "connections-per-ip", 32, "per-IP active connections and accepts/sec")
	flag.IntVar(&cfg.RequestsPerSecond, "requests-per-second", 60, "per-IP TCP/HTTP requests/sec")
	flag.IntVar(&cfg.UDPPacketsPerSecond, "udp-per-second", cfg.UDPPacketsPerSecond, "per-IP UDP packets/sec")
	matchFlag := flag.Uint("match-flag", uint(cfg.MatchFlag), "room flag mask indicating a live match; 0 disables inference")
	flag.Parse()
	cfg.MatchFlag = uint32(*matchFlag)
	if (*cert == "") != (*key == "") {
		return fmt.Errorf("provide both TLS certificate and key")
	}
	if *cert != "" {
		pair, err := tls.LoadX509KeyPair(*cert, *key)
		if err != nil {
			return fmt.Errorf("cannot load TLS certificate/key")
		}
		cfg.TLSConfig = &tls.Config{Certificates: []tls.Certificate{pair}, MinVersion: tls.VersionTLS12}
	}
	s, err := psnr.New(cfg)
	if err != nil {
		return err
	}
	if err = s.Start(*addr); err != nil {
		return err
	}
	defer s.Close()
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	errCh := make(chan error, 1)
	var hs *http.Server
	if *httpAddr != "" {
		hs = &http.Server{Addr: *httpAddr, Handler: s.Handler(), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 10 * time.Second, WriteTimeout: 10 * time.Second, IdleTimeout: 30 * time.Second, MaxHeaderBytes: 8192, ErrorLog: log.New(io.Discard, "", 0)}
		go func() { errCh <- hs.ListenAndServe() }()
	}
	fmt.Println("OveredV ready (access logging disabled)")
	select {
	case <-ctx.Done():
	case <-errCh:
		if hs != nil {
			hs.Close()
		}
		return fmt.Errorf("HTTP listener stopped")
	}
	if hs != nil {
		shutdown, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		hs.Shutdown(shutdown)
	}
	return nil
}
