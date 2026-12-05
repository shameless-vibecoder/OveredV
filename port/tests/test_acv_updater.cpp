#include "acv_updater.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}
constexpr const char* release_url =
    "https://github.com/shameless-vibecoder/OveredV/releases/tag/v0.1.10-alpha";
std::string release_json(std::string_view tag = "v0.1.10-alpha") {
    return "{\"tag_name\":\"" + std::string(tag) + "\",\"html_url\":\"" + release_url + "\"}";
}
void version_tests() {
    const std::vector<std::string> ordered = {
        "v0.1.8-alpha", "v0.1.9-alpha", "v0.1.10-alpha", "v0.2.0", "v1.0.0"};
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        for (std::size_t j = 0; j < ordered.size(); ++j) {
            require(acv::updater_compare_versions(ordered[i], ordered[j]) ==
                        (i < j ? -1 : (i > j ? 1 : 0)), "numeric release ordering");
        }
    }
    const std::vector<std::string> semver = {
        "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta",
        "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0"};
    for (std::size_t i = 1; i < semver.size(); ++i) {
        require(acv::updater_compare_versions(semver[i - 1], semver[i]) == -1,
                "SemVer prerelease precedence");
        require(acv::updater_compare_versions(semver[i], semver[i - 1]) == 1,
                "SemVer reverse precedence");
    }
    const std::array<std::array<const char*, 2>, 6> equivalents{{
        {{"v1.0.0", "1.0.0"}}, {{"1.0.0+build.1", "1.0.0+build.2"}},
        {{"1.0.0-alpha+foo", "v1.0.0-alpha+bar"}}, {{"0.0.0", "v0.0.0"}},
        {{"1.0.0+001", "1.0.0"}}, {{"", ""}}
    }};
    for (const auto& pair : equivalents)
        require(acv::updater_compare_versions(pair[0], pair[1]) == 0, "equivalent versions");
    require(acv::updater_compare_versions("1.0.0-9", "1.0.0-a") == -1,
            "numeric identifier before alphabetic");
    require(acv::updater_compare_versions("1.0.0-A", "1.0.0-a") == -1,
            "case sensitive prerelease");
    require(acv::updater_compare_versions("999999999999999999999999.0.0", "2.0.0") == 1,
            "unbounded core numbers");
    require(acv::updater_compare_versions("1.0.0-99999999999999999999", "1.0.0-100000000000000000000") == -1,
            "unbounded prerelease numbers");
    const std::vector<std::string> invalid = {
        "", "v", "1", "1.0", "1.0.0.0", "V1.0.0", "01.0.0", "1.00.0", "1.0.01",
        "1.0.-1", "1.0.0-", "1.0.0+", "1.0.0-alpha..1", "1.0.0-01", "1.0.0+foo..bar",
        " 1.0.0", "1.0.0\n", "1.0.0-alpha_beta", "1.0.0+foo+bar",
        std::string("1.0.0\0evil", 10)};
    for (const auto& value : invalid) {
        require(acv::updater_compare_versions(value, "0.0.0") == -1, "invalid below valid");
        require(acv::updater_compare_versions("0.0.0", value) == 1, "valid above invalid");
        require(acv::updater_compare_versions(value, value) == 0, "invalid reflexivity");
    }
    require(acv::updater_compare_versions("garbage-a", "garbage-b") == -1,
            "deterministic invalid ordering");
}
void json_tests() {
    std::string tag, url;
    require(acv::updater_parse_github_release_json(release_json(), tag, url), "basic JSON");
    require(tag == "v0.1.10-alpha" && url == release_url, "extracted fields");
    const std::string escaped = R"({"tag_name":"v0.1.10-\"\\\/\b\f\n\r\t\u0041\u00e9\uD83D\uDE00","html_url":"https:\/\/github.com\/shameless-vibecoder\/OveredV\/releases\/tag\/v0.1.10\u002dalpha","other":[null,true,false,-1.25e+2,{"a":0}]})";
    require(acv::updater_parse_github_release_json(escaped, tag, url), "JSON escapes and nested values");
    require(tag == "v0.1.10-\"\\/\b\f\n\r\tA\xc3\xa9\xf0\x9f\x98\x80", "all escapes decoded");
    require(url == release_url, "escaped allowlisted URL");
    require(acv::updater_parse_github_release_json(
        " \r\n{\"html_url\":\"" + std::string(release_url) +
        "\",\"tag_name\":\"v1.0.0-\xc3\xa9\"}\t", tag, url), "UTF-8 and whitespace");
    const std::vector<std::string> bad_urls = {
        "https://example.com/", "http://github.com/shameless-vibecoder/OveredV/",
        "https://github.com.evil/shameless-vibecoder/OveredV/",
        "https://github.com@evil/shameless-vibecoder/OveredV/",
        "https://github.com/shameless-vibecoder/OveredV-evil/",
        "https://github.com/shameless-vibecoder/overedv/",
        "https://github.com/shameless-vibecoder/OveredV",
        "https://github.com/shameless-vibecoder/OveredV/;evil",
        "https://github.com/shameless-vibecoder/OveredV/\\u0000evil",
        "https://github.com/shameless-vibecoder/OveredV/\\n",
        "file:///tmp/evil"};
    std::vector<std::string> invalid = {
        "", "null", "[]", "{}", R"({"tag_name":"v1.0.0"})",
        "{\"html_url\":\"" + std::string(release_url) + "\"}",
        "{\"tag_name\":null,\"html_url\":\"" + std::string(release_url) + "\"}",
        release_json() + "garbage", release_json() + "{}", release_json().substr(0, 20),
        R"({"tag_name":"\x41"})", R"({"tag_name":"\uD800"})",
        R"({"tag_name":"\uDC00"})", R"({"tag_name":"\uD800\u0041"})",
        R"({"tag_name":"\u12"})", R"({"tag_name":"\uZZZZ"})",
        "{\"tag_name\":\"line\nbreak\"}",
        "{\"tag_name\":\"" + std::string("\xc0\xaf", 2) + "\"}",
        "{\"tag_name\":\"" + std::string("\xed\xa0\x80", 3) + "\"}",
        "{\"tag_name\":\"" + std::string("\xf4\x90\x80\x80", 4) + "\"}",
        "{\"tag_name\":\"" + std::string("\xe2", 1) + "\"}",
        "{\"tag_name\":\"\",\"html_url\":\"" + std::string(release_url) + "\"}",
        "{\"tag_name\":\"v1\",\"tag_name\":\"v2\",\"html_url\":\"" + std::string(release_url) + "\"}",
        "{\"tag_name\":\"v1\",\"html_url\":\"" + std::string(release_url) + "\",\"html_url\":\"evil\"}",
        "{\"nested\":" + release_json() + "}",
        "{\"tag_name\":\"v1\",\"html_url\":false}",
        "{\"tag_name\":\"v1\",\"html_url\":\"" + std::string(release_url) + "\",}",
        std::string(128U * 1024U + 1U, ' ')
    };
    for (const auto& bad : bad_urls)
        invalid.push_back("{\"tag_name\":\"v1.0.0\",\"html_url\":\"" + bad + "\"}");
    for (const char* bad_value : {"01", "-", "1.", "1e", "1e+", "tru", "[1,]", "{\"x\":1,}"}) {
        std::string document = release_json();
        document.pop_back();
        invalid.push_back(document + ",\"unknown\":" + bad_value + "}");
    }
    std::string deep = release_json();
    deep.pop_back();
    invalid.push_back(deep + ",\"deep\":" + std::string(70, '[') + "0" + std::string(70, ']') + "}");
    const auto good = release_json();
    for (std::size_t i = 0; i < good.size(); ++i) invalid.push_back(good.substr(0, i));
    for (const auto& document : invalid) {
        tag = "stale"; url = "stale";
        require(!acv::updater_parse_github_release_json(document, tag, url), "reject invalid JSON or URL");
        require(tag.empty() && url.empty(), "clear outputs on failure");
    }
    require(!acv::updater_parse_github_release_json(good, tag, tag), "reject aliased outputs");
    // Input may alias an output: parsing must finish before clearing outputs.
    tag = good;
    require(acv::updater_parse_github_release_json(tag, tag, url), "input/output aliasing");
}
void rejection_tests() {
    require(!acv::open_url_external(nullptr), "reject null URL");
    const std::vector<std::string> unsafe = {
        "", "file:///tmp/test", "javascript:alert(1)", "ftp://example.com", "//example.com",
        "https://", "http://", "https:///path", "https://?query", "https://:80/",
        " https://example.com", "https://example.com/a b", "https://example.com/\n",
        "https://example.com/\r", "https://example.com/\t", "https://example.com/\x7f",
        "https://example.com/;touch", "https://example.com/$(id)", "https://example.com/`id`",
        "https://example.com/a&b", "https://example.com/a|b", "https://example.com/'",
        "https://example.com/\"", "https://example.com/\\evil", "https://example.com/<x>",
        "https://example.com/(x)", "https://example.com/{x}", "https://user@evil/",
        "https://example.com/\xc3\xa9", std::string("https://example.com/") + std::string(8192, 'a')};
    for (const auto& url : unsafe) require(!acv::open_url_external(url.c_str()), "unsafe URL rejected");
}
void disabled_tests() {
    acv::updater_start_check("v0.1.9-alpha", false);
    acv::updater_start_check(nullptr, false);
    const auto status = acv::updater_get_status();
    require(status.state == acv::UpdateStatus::Idle, "disabled updater remains idle");
    require(status.current_version.empty() && status.latest_version.empty() && status.release_url.empty(),
            "disabled updater has no side effects");
}

#ifndef _WIN32
const char* env(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}
int fake_tool(int argc, char** argv, bool curl) {
    // A host tool must never see the AppImage library path.
    const std::string mode = env("ACV_UPDATER_TEST_MODE");
    const char* ld = std::getenv("LD_LIBRARY_PATH");
    if (mode == "original") {
        if (!ld || std::strcmp(ld, "/original/host/libs") != 0) return 90;
    } else if (mode == "untouched") {
        if (!ld || std::strcmp(ld, "/unchanged/host/libs") != 0) return 91;
    } else if (ld) return 92;
    if (!curl) {
        if (argc != 2 || std::string_view(argv[1]) != release_url) return 93;
        const int fd = open(env("ACV_UPDATER_TEST_MARKER"), O_WRONLY | O_CREAT, 0600);
        if (fd < 0) return 94;
        close(fd);
        return 0;
    }
    const std::array<std::string_view, 11> args = {"curl", "-fsSL", "--connect-timeout", "3",
        "--max-time", "4", "-A", "OveredV-Updater", "-H", "Accept: application/vnd.github+json",
        "https://api.github.com/repos/shameless-vibecoder/OveredV/releases/latest"};
    if (argc != 11) return 95;
    for (int i = 0; i < argc; ++i)
        if (std::string_view(argv[i]) != args[static_cast<std::size_t>(i)]) return 96;
    if (mode == "slow" || mode == "timeout" || mode == "exit") {
        for (;;) pause();
    }
    if (mode == "failure") return 22;
    if (mode == "oversize") std::cout << std::string(128U * 1024U + 1U, ' ');
    else if (mode == "malformed") std::cout << "{bad}";
    else if (mode == "invalid-tag") std::cout << release_json("not-a-version");
    else if (mode == "exact-limit") {
        const auto document = release_json();
        std::cout << document << std::string(128U * 1024U - document.size(), ' ');
    } else std::cout << release_json();
    return 0;
}
int scenario(const std::string& mode, const char* directory) {
    require(setenv("PATH", directory, 1) == 0, "set fake tool path");
    require(setenv("ACV_UPDATER_TEST_MODE", mode.c_str(), 1) == 0, "set mode");
    require(setenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "0", 1) == 0, "set AppImage marker");
    require(setenv("LD_LIBRARY_PATH", "/appimage/bundled/libs", 1) == 0, "set bundled path");
    if (mode == "original") {
        require(setenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "1", 1) == 0, "original marker");
        require(setenv("OVEREDV_ORIG_LD_LIBRARY_PATH", "/original/host/libs", 1) == 0, "original path");
    } else if (mode == "empty-original") {
        require(setenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "1", 1) == 0, "empty marker");
        require(setenv("OVEREDV_ORIG_LD_LIBRARY_PATH", "", 1) == 0, "empty original");
    } else if (mode == "untouched") {
        unsetenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
        require(setenv("LD_LIBRARY_PATH", "/unchanged/host/libs", 1) == 0, "untouched path");
    }
    const std::string marker = std::string(directory) + "/opened-" + mode;
    require(setenv("ACV_UPDATER_TEST_MARKER", marker.c_str(), 1) == 0, "marker path");
    if (mode == "open" || mode == "original" || mode == "untouched") {
        require(acv::open_url_external(release_url), "exec xdg-open");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!std::filesystem::exists(marker) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(std::filesystem::exists(marker), "xdg-open received URL and restored environment");
        std::filesystem::remove(marker);
    }
    if (mode == "missing-tools") {
        const std::string absent = std::string(directory) + "/absent";
        require(setenv("PATH", absent.c_str(), 1) == 0, "missing tool path");
        require(!acv::open_url_external(release_url), "report xdg-open exec failure");
    }
    disabled_tests();
    const auto started = std::chrono::steady_clock::now();
    const bool up_to_date = mode == "current" || mode == "ahead";
    const char* current = mode == "current" ? "v0.1.10-alpha" :
                          (mode == "ahead" ? "v1.0.0" : "v0.1.9-alpha");
    acv::updater_start_check(mode == "null-current" ? nullptr : current, true);
    acv::updater_start_check("v99.0.0", true);
    if (mode == "exit") {
        // Returning from main exercises the singleton's automatic shutdown.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return 0;
    }
    if (mode == "slow") {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        acv::updater_shutdown();
        require(std::chrono::steady_clock::now() - started < std::chrono::seconds(2),
                "shutdown cancels subprocess promptly");
    } else {
        const auto deadline = started + std::chrono::seconds(6);
        while (acv::updater_get_status().state == acv::UpdateStatus::Checking &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        acv::updater_shutdown();
    }
    const auto result = acv::updater_get_status();
    const bool failure = mode == "failure" || mode == "oversize" || mode == "malformed" ||
                         mode == "invalid-tag" || mode == "slow" || mode == "timeout" ||
                         mode == "null-current" || mode == "missing-tools";
    require(result.state == (failure ? acv::UpdateStatus::Failed :
                (up_to_date ? acv::UpdateStatus::UpToDate : acv::UpdateStatus::UpdateAvailable)),
            "runtime result state");
    require(result.current_version == (mode == "null-current" ? "" : current), "one-shot check");
    if (!failure) require(result.latest_version == "v0.1.10-alpha" &&
                          result.release_url == release_url, "runtime result fields");
    else require(result.latest_version.empty() && result.release_url.empty(), "failure clears fields");
    acv::updater_shutdown();
    acv::updater_start_check("v99.0.0", true);
    require(acv::updater_get_status().state == result.state, "shutdown is terminal");
    int status = 0;
    errno = 0;
    require(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD, "no unreaped children");
    return 0;
}
void runtime_tests(const char* executable) {
    const auto absolute = std::filesystem::absolute(executable).string();
    std::string pattern = (std::filesystem::temp_directory_path() / "acv-updater-XXXXXX").string();
    char* temporary = mkdtemp(pattern.data());
    require(temporary != nullptr, "temporary tool directory");
    const std::filesystem::path directory(temporary);
    std::filesystem::create_symlink(absolute, directory / "curl");
    std::filesystem::create_symlink(absolute, directory / "xdg-open");
    for (const char* mode : {"available", "current", "ahead", "original", "empty-original",
                            "untouched", "failure", "oversize", "exact-limit", "malformed",
                            "invalid-tag", "null-current", "slow", "timeout", "open",
                            "missing-tools", "exit"}) {
        const pid_t pid = fork();
        require(pid >= 0, "fork isolated runtime test");
        if (pid == 0) {
            execl(absolute.c_str(), absolute.c_str(), "--scenario", mode, directory.c_str(),
                  static_cast<char*>(nullptr));
            _exit(127);
        }
        int status = 0;
        pid_t result = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while ((result = waitpid(pid, &status, WNOHANG)) == 0 &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (result == 0) { kill(pid, SIGKILL); waitpid(pid, &status, 0); }
        if (result != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            std::cerr << "Runtime scenario failed: " << mode << '\n';
            std::filesystem::remove_all(directory);
            require(false, "runtime scenario");
        }
    }
    std::filesystem::remove_all(directory);
}
#endif
} // namespace

int main(int argc, char** argv) {
#ifndef _WIN32
    const std::string name = std::filesystem::path(argv[0]).filename().string();
    if (name == "curl" || name == "xdg-open") return fake_tool(argc, argv, name == "curl");
    if (argc == 4 && std::string_view(argv[1]) == "--scenario") return scenario(argv[2], argv[3]);
#else
    (void)argc;
    (void)argv;
#endif
    version_tests();
    json_tests();
    rejection_tests();
    disabled_tests();
#ifndef _WIN32
    runtime_tests(argv[0]);
#endif
    acv::updater_shutdown();
    acv::updater_shutdown();
    acv::updater_start_check("v1.0.0", true);
    require(acv::updater_get_status().state == acv::UpdateStatus::Idle, "no starts after shutdown");
    std::cout << "All updater tests passed\n";
}
