#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace acv {
struct MapRegionDot {
    std::string region;
    float lat = 0.0f;
    float lon = 0.0f;
    int pilots = 0;
    int overed_pilots = 0;
    int independent_pilots = 0;
    int open_rooms = 0;
    int in_match = 0;
};
struct TacticalMapSnapshot {
    bool valid = false;
    bool loading = false;
    std::string error;
    // /api/map has no server identity or relay policy. Keep safe defaults.
    std::string server_name;
    bool relay_only = true;
    int64_t updated_unix = 0;
    int total_pilots = 0;
    int overed_pilots = 0;
    int independent_pilots = 0;
    int open_rooms = 0;
    int in_match = 0;
    std::vector<MapRegionDot> regions;
};
struct MapPolyPoint { float lon; float lat; };
struct MapPolyline { const MapPolyPoint* pts; size_t count; };

// Exact schema, unique required fields, <=128 regions, <=128 KiB input.
// Failure resets out; numbers must fit their destination and counts be nonnegative.
bool tactical_map_parse_json(const std::string& map_json, TacticalMapSnapshot& out);
// DNS/IPv4 or bracketed IPv6 host only; HTTPS uses its default port (443).
bool tactical_map_build_url(const std::string& host, int http_port, bool use_https,
                            std::string& out_url);
// Nonfinite coordinates map to the center; negative/nonfinite extents collapse.
void tactical_map_project(float lon, float lat, float x, float y, float w, float h,
                          float& out_x, float& out_y);
// Aspect-preserving cropped world viewport (lat [-56, +84], aspect 2.38:1 matching overed.link)
// centered inside (x, y, w, h) so coastlines never stretch or squish vertically.
void tactical_map_fit_viewport(float x, float y, float w, float h,
                               float& out_x, float& out_y, float& out_w, float& out_h);
void tactical_map_project_viewport(float lon, float lat, float x, float y, float w, float h,
                                   float& out_x, float& out_y);
const MapPolyline* tactical_map_world_outlines(size_t& out_count);
// One background worker, latest requested URL wins. Never joins on UI calls.
// Same-URL attempts (including failures) are limited to once per 15 seconds.
void tactical_map_start_fetch(const std::string& host, int http_port = 36101,
                             bool use_https = false, bool use_v2 = false);
// Immediately hides results and invalidates pending/in-flight publication.
// Does not reset throttling. Worker is stopped and joined at normal exit.
void tactical_map_clear();
TacticalMapSnapshot tactical_map_snapshot();
} // namespace acv
