#pragma once

#include <string>

namespace acv {

struct UpdateStatus {
    enum State { Idle, Checking, UpToDate, UpdateAvailable, Failed } state = Idle;
    std::string current_version;
    std::string latest_version;
    std::string release_url;
};

// SemVer 2.0 ordering, accepting an optional lowercase 'v'. Build metadata is
// ignored. Invalid versions sort below valid versions, then lexicographically.
// Numeric components have no integer-size limit. Returns exactly -1, 0 or 1.
int updater_compare_versions(const std::string& a, const std::string& b);

// Requires a complete JSON object with unique, nonempty top-level string fields
// tag_name/html_url. Outputs are cleared on failure (and must be distinct).
// The release URL must belong to https://github.com/shameless-vibecoder/OveredV/.
bool updater_parse_github_release_json(const std::string& json,
                                       std::string& out_tag,
                                       std::string& out_html_url);

// Starts at most once. Disabled calls have no effect. Shutdown is terminal,
// cancels outstanding work, and joins the worker; also performed at normal exit.
void updater_start_check(const char* current_version, bool enabled);
UpdateStatus updater_get_status();
void updater_shutdown();

// Accepts only safe, ASCII http(s) URLs. No shell is involved. On POSIX success
// means xdg-open was executed, not that the desktop finished opening the URL.
bool open_url_external(const char* url);

} // namespace acv
