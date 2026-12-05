// SPDX-License-Identifier: MIT
package psnr

import (
	"encoding/csv"
	"encoding/json"
	"errors"
	"io"
	"math"
	"net"
	"net/http"
	"net/netip"
	"os"
	"strconv"
	"strings"
	"time"

	"overedv/server/web"
)

type location struct {
	Region string  `json:"region"`
	Lat    float64 `json:"lat"`
	Lon    float64 `json:"lon"`
}
type geoBlock struct {
	start, end netip.Addr
	loc        location
}

func loadGeo(path string) ([]geoBlock, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	r := csv.NewReader(io.LimitReader(f, 16<<20))
	r.FieldsPerRecord = -1
	var out []geoBlock
	for {
		row, err := r.Read()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, err
		}
		if len(row) == 0 || strings.HasPrefix(row[0], "#") {
			continue
		}
		if row[0] == "cidr" || row[0] == "start" {
			continue
		}
		var b geoBlock
		var region, lat, lon string
		if len(row) == 4 {
			prefix, err := netip.ParsePrefix(strings.TrimSpace(row[0]))
			if err != nil || !prefix.Addr().Is4() {
				return nil, errors.New("CIDR")
			}
			prefix = prefix.Masked()
			b.start = prefix.Addr()
			a := b.start.As4()
			v := be.Uint32(a[:])
			bits := 32 - prefix.Bits()
			v |= uint32((uint64(1) << bits) - 1)
			be.PutUint32(a[:], v)
			b.end = netip.AddrFrom4(a)
			region, lat, lon = row[1], row[2], row[3]
		} else if len(row) == 5 {
			b.start, err = netip.ParseAddr(strings.TrimSpace(row[0]))
			if err != nil {
				return nil, err
			}
			b.end, err = netip.ParseAddr(strings.TrimSpace(row[1]))
			if err != nil || !b.start.Is4() || !b.end.Is4() || b.start.Compare(b.end) > 0 {
				return nil, errors.New("range")
			}
			region, lat, lon = row[2], row[3], row[4]
		} else {
			return nil, errors.New("columns")
		}
		la, e1 := strconv.ParseFloat(strings.TrimSpace(lat), 64)
		lo, e2 := strconv.ParseFloat(strings.TrimSpace(lon), 64)
		if e1 != nil || e2 != nil || math.IsNaN(la) || math.IsNaN(lo) || math.IsInf(la, 0) || math.IsInf(lo, 0) || math.Abs(la) > 90 || math.Abs(lo) > 180 || len(region) > 64 {
			return nil, errors.New("coordinates")
		}
		b.loc = location{region, math.Round(la/2) * 2, math.Round(lo/2) * 2}
		out = append(out, b)
		if len(out) > 100000 {
			return nil, errors.New("row limit")
		}
	}
	return out, nil
}
func (s *Server) locate(ip net.IP) location {
	addr, ok := netip.AddrFromSlice(ip.To4())
	if ok {
		for _, b := range s.geo {
			if addr.Compare(b.start) >= 0 && addr.Compare(b.end) <= 0 {
				return b.loc
			}
		}
	}
	return location{Region: "Relay Region", Lat: 0, Lon: 0}
}

type roomStatus struct {
	ID         uint64 `json:"id"`
	Owner      string `json:"owner"`
	Players    int    `json:"players"`
	MaxPlayers byte   `json:"max_players"`
	Flags      uint32 `json:"flags"`
}
type stats struct {
	ServerName        string       `json:"server_name"`
	Version           string       `json:"version"`
	RelayOnly         bool         `json:"relay_only"`
	UptimeSec         int64        `json:"uptime_sec"`
	OnlinePilots      int          `json:"online_pilots"`
	OpenRooms         int          `json:"open_rooms"`
	ActiveMatches     int          `json:"active_matches"`
	Rooms             []roomStatus `json:"rooms"`
	LeaderboardsCount int          `json:"leaderboards_count"`
}
type regionStatus struct {
	location
	Pilots    int `json:"pilots"`
	OpenRooms int `json:"open_rooms"`
	InMatch   int `json:"in_match"`
}
type mapStatus struct {
	UpdatedUnix int64          `json:"updated_unix"`
	TotalPilots int            `json:"total_pilots"`
	OpenRooms   int            `json:"open_rooms"`
	InMatch     int            `json:"in_match"`
	Regions     []regionStatus `json:"regions"`
}

func (s *Server) snapshot() (stats, mapStatus) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st := stats{ServerName: s.cfg.Name, Version: "1.0.0", RelayOnly: s.cfg.RelayOnly, UptimeSec: int64(time.Since(s.start).Seconds()), OnlinePilots: len(s.users), Rooms: make([]roomStatus, 0), LeaderboardsCount: len(s.scores)}
	mp := mapStatus{UpdatedUnix: time.Now().Unix(), TotalPilots: len(s.users), Regions: make([]regionStatus, 0)}
	regions := make(map[location]*regionStatus)
	matches := make(map[uint32]bool)
	for _, c := range s.users {
		if regions[c.region] == nil {
			regions[c.region] = &regionStatus{location: c.region}
		}
		regions[c.region].Pilots++
	}
	for _, r := range s.rooms {
		owner := r.members[r.owner]
		st.Rooms = append(st.Rooms, roomStatus{r.id, owner.name, len(r.members), r.max, r.flags})
		if s.cfg.MatchFlag != 0 && r.flags&s.cfg.MatchFlag != 0 {
			st.ActiveMatches++
			for _, c := range r.members {
				if !matches[c.id] {
					regions[c.region].InMatch++
					matches[c.id] = true
				}
			}
		} else if len(r.members) < int(r.max) {
			st.OpenRooms++
			regions[owner.region].OpenRooms++
		}
	}
	mp.OpenRooms = st.OpenRooms
	mp.InMatch = len(matches)
	for _, v := range regions {
		mp.Regions = append(mp.Regions, *v)
	}
	return st, mp
}
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	jsonReply := func(w http.ResponseWriter, r *http.Request, v any) {
		if r.Method != "GET" {
			w.WriteHeader(http.StatusMethodNotAllowed)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		json.NewEncoder(w).Encode(v)
	}
	mux.HandleFunc("/api/stats", func(w http.ResponseWriter, r *http.Request) { st, _ := s.snapshot(); jsonReply(w, r, st) })
	mux.HandleFunc("/api/map", func(w http.ResponseWriter, r *http.Request) { _, mp := s.snapshot(); jsonReply(w, r, mp) })
	var files http.Handler = http.FileServer(http.FS(web.Files))
	if s.cfg.WebDir != "" {
		files = http.FileServer(http.Dir(s.cfg.WebDir))
	}
	mux.Handle("/", files)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		host, _, err := net.SplitHostPort(r.RemoteAddr)
		ip := net.ParseIP(host)
		s.mu.Lock()
		allowed := err == nil && ip != nil && s.allow(s.key(ip), 'r')
		s.mu.Unlock()
		if !allowed {
			http.Error(w, "rate limit", 429)
			return
		}
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Header().Set("Content-Security-Policy", "default-src 'self'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'")
		mux.ServeHTTP(w, r)
	})
}
