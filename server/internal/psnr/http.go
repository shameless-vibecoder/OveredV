// SPDX-License-Identifier: MIT
package psnr

import (
	"compress/gzip"
	"encoding/csv"
	"encoding/json"
	"errors"
	"io"
	"math"
	"net"
	"net/http"
	"net/netip"
	"os"
	"slices"
	"sort"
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
	start, end uint32
	locIdx     uint32
}

func addrToU32(a netip.Addr) uint32 {
	b := a.As4()
	return be.Uint32(b[:])
}

func loadGeo(path string) ([]geoBlock, []location, bool, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, nil, false, err
	}
	defer f.Close()
	var src io.Reader = f
	if strings.HasSuffix(strings.ToLower(path), ".gz") {
		gz, err := gzip.NewReader(f)
		if err != nil {
			return nil, nil, false, err
		}
		defer gz.Close()
		src = gz
	}
	r := csv.NewReader(io.LimitReader(src, 256<<20))
	r.FieldsPerRecord = -1
	r.ReuseRecord = true
	var out []geoBlock
	var locs []location
	locIndex := make(map[location]uint32)
	for {
		row, err := r.Read()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, nil, false, err
		}
		if len(row) == 0 || strings.HasPrefix(row[0], "#") {
			continue
		}
		if row[0] == "cidr" || row[0] == "start" {
			continue
		}
		var start, end uint32
		var region, lat, lon string
		if len(row) == 4 {
			prefix, err := netip.ParsePrefix(strings.TrimSpace(row[0]))
			if err != nil || !prefix.Addr().Is4() {
				return nil, nil, false, errors.New("CIDR")
			}
			prefix = prefix.Masked()
			start = addrToU32(prefix.Addr())
			bits := 32 - prefix.Bits()
			end = start | uint32((uint64(1)<<bits)-1)
			region, lat, lon = row[1], row[2], row[3]
		} else if len(row) == 5 {
			sa, err := netip.ParseAddr(strings.TrimSpace(row[0]))
			if err != nil {
				return nil, nil, false, err
			}
			ea, err := netip.ParseAddr(strings.TrimSpace(row[1]))
			if err != nil || !sa.Is4() || !ea.Is4() || sa.Compare(ea) > 0 {
				return nil, nil, false, errors.New("range")
			}
			start, end = addrToU32(sa), addrToU32(ea)
			region, lat, lon = row[2], row[3], row[4]
		} else {
			return nil, nil, false, errors.New("columns")
		}
		la, e1 := strconv.ParseFloat(strings.TrimSpace(lat), 64)
		lo, e2 := strconv.ParseFloat(strings.TrimSpace(lon), 64)
		if e1 != nil || e2 != nil || math.IsNaN(la) || math.IsNaN(lo) || math.IsInf(la, 0) || math.IsInf(lo, 0) || math.Abs(la) > 90 || math.Abs(lo) > 180 || len(region) > 64 {
			return nil, nil, false, errors.New("coordinates")
		}
		loc := location{strings.TrimSpace(region), math.Round(la/2) * 2, math.Round(lo/2) * 2}
		idx, ok := locIndex[loc]
		if !ok {
			idx = uint32(len(locs))
			locIndex[loc] = idx
			locs = append(locs, loc)
		}
		out = append(out, geoBlock{start: start, end: end, locIdx: idx})
		if len(out) > 4000000 {
			return nil, nil, false, errors.New("row limit")
		}
	}
	out = slices.Clip(out)
	locs = slices.Clip(locs)
	// Check if ranges are sorted and disjoint so locate() can use O(log N) binary search.
	// If unsorted, sort a copy only if the sorted order is strictly disjoint (preserving
	// first-match precedence for custom overlapping CSVs with fallback 0.0.0.0/0 rows).
	disjoint := true
	sorted := true
	for i := 1; i < len(out); i++ {
		if out[i].start < out[i-1].start {
			sorted = false
			break
		}
		if out[i].start <= out[i-1].end {
			disjoint = false
		}
	}
	if !sorted && len(out) > 1 {
		ordered := make([]geoBlock, len(out))
		copy(ordered, out)
		sort.Slice(ordered, func(i, j int) bool {
			if ordered[i].start != ordered[j].start {
				return ordered[i].start < ordered[j].start
			}
			return ordered[i].end < ordered[j].end
		})
		disjoint = true
		for i := 1; i < len(ordered); i++ {
			if ordered[i].start <= ordered[i-1].end {
				disjoint = false
				break
			}
		}
		if disjoint {
			out = ordered
		}
	}
	return out, locs, disjoint, nil
}
func (s *Server) locate(ip net.IP) location {
	ip4 := ip.To4()
	if ip4 != nil && len(s.geo) > 0 {
		v := be.Uint32(ip4)
		if s.geoDisjoint {
			i := sort.Search(len(s.geo), func(i int) bool { return s.geo[i].end >= v })
			if i < len(s.geo) && v >= s.geo[i].start && v <= s.geo[i].end {
				return s.geoLocs[s.geo[i].locIdx]
			}
		} else {
			for _, b := range s.geo {
				if v >= b.start && v <= b.end {
					return s.geoLocs[b.locIdx]
				}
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
type rpcnStats struct {
	Online       bool `json:"online"`
	OnlinePilots int  `json:"online_pilots"`
}
type stats struct {
	ServerName        string       `json:"server_name"`
	Version           string       `json:"version"`
	RelayOnly         bool         `json:"relay_only"`
	Unranked          bool         `json:"unranked,omitempty"`
	UptimeSec         int64        `json:"uptime_sec"`
	OnlinePilots      int          `json:"online_pilots"`
	OpenRooms         int          `json:"open_rooms"`
	ActiveMatches     int          `json:"active_matches"`
	Rooms             []roomStatus `json:"rooms"`
	LeaderboardsCount int          `json:"leaderboards_count"`
	RPCN              *rpcnStats   `json:"rpcn,omitempty"`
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

var rpcnHTTPClient = &http.Client{Timeout: 1200 * time.Millisecond}

func (s *Server) fetchRPCNStats() *rpcnStats {
	if s.cfg.RPCNStatsURL == "" {
		return nil
	}
	s.rpcnMu.Lock()
	if s.rpcnCached != nil && time.Since(s.rpcnCachedAt) < 5*time.Second {
		cp := *s.rpcnCached
		s.rpcnMu.Unlock()
		return &cp
	}
	s.rpcnMu.Unlock()

	res := &rpcnStats{Online: false, OnlinePilots: 0}
	resp, err := rpcnHTTPClient.Get(s.cfg.RPCNStatsURL)
	if err == nil {
		defer resp.Body.Close()
		if resp.StatusCode == http.StatusOK {
			var payload struct {
				NumUsers int `json:"num_users"`
			}
			if json.NewDecoder(io.LimitReader(resp.Body, 64*1024)).Decode(&payload) == nil {
				res.Online = true
				if payload.NumUsers > 0 {
					res.OnlinePilots = payload.NumUsers
				}
			}
		}
	}

	s.rpcnMu.Lock()
	s.rpcnCached = res
	s.rpcnCachedAt = time.Now()
	cp := *res
	s.rpcnMu.Unlock()
	return &cp
}

func (s *Server) snapshot() (stats, mapStatus) {
	s.mu.Lock()
	lbCount := len(s.scores)
	if s.cfg.Unranked {
		lbCount = 0
	}
	st := stats{ServerName: s.cfg.Name, Version: "1.0.0", RelayOnly: s.cfg.RelayOnly, Unranked: s.cfg.Unranked, UptimeSec: int64(time.Since(s.start).Seconds()), OnlinePilots: len(s.users), Rooms: make([]roomStatus, 0), LeaderboardsCount: lbCount}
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
	s.mu.Unlock()
	st.RPCN = s.fetchRPCNStats()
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
	s.registerRPCNWebRoutes(mux)
	var files http.Handler = http.FileServer(http.FS(web.Files))
	if s.cfg.WebDir != "" {
		files = http.FileServer(http.Dir(s.cfg.WebDir))
	}
	mux.Handle("/", files)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		ip := s.clientIPForRateLimit(r)
		s.mu.Lock()
		allowed := ip != nil && s.allow(s.key(ip), 'r')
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
