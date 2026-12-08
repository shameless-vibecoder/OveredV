#pragma once

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace acv
{
// Windows archive names are ASCII, case-insensitive, and cannot use ADS, device
// names, trailing-dot aliases, or data/runtime paths, even below an allowed tree.
inline bool update_archive_path_allowed(const std::string &raw)
{
    if (raw.empty() || raw.size() > 240 || raw.front() == '/' || raw.front() == '\\')
        return false;
    std::string s = raw;
    for (char &c : s)
    {
        if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126 || c == '\\' ||
            c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return false;
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    if (s.find("//") != std::string::npos)
        return false;
    const bool directory = s.back() == '/';
    if (directory)
        s.pop_back();
    size_t off = 0;
    while (off < s.size())
    {
        size_t end = s.find('/', off);
        if (end == std::string::npos)
            end = s.size();
        const std::string part = s.substr(off, end - off);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ')
            return false;
        const std::string base = part.substr(0, part.find('.'));
        if (base == "con" || base == "prn" || base == "aux" || base == "nul" ||
            (base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) && base[3] >= '0' &&
             base[3] <= '9'))
            return false;
        for (const char *denied :
             {"overedv_game.dll", "overedv_game.so", "gamedata", "portable.txt",
              "acv_launcher.ini", "rpcn_account.ini", "overedv.log", "overedv.prev.log"})
            if (part == denied)
                return false;
        if (off == 0) {
            for (const char *top_denied : {"work", "tools", "shader_cache"})
                if (part == top_denied)
                    return false;
        }
        off = end + 1;
    }
    if (s.empty() || s.find("//") != std::string::npos)
        return false;
    const size_t slash = s.find('/');
    const std::string top = s.substr(0, slash);
    for (const char *tree : {"bin", "scripts", "port", "ps3recomp", "licenses"})
        if (top == tree)
            return slash != std::string::npos || directory;
    if (directory || slash != std::string::npos)
        return false;
    return top == "overedv.exe" || top == "sdl2.dll" || top == "readme.txt" || top == "license" ||
           top == "third_party_notices.md";
}

// Validate both central and local names before invoking tar. Reject links,
// alternate Unicode-path extras, multidisk/ZIP64/encrypted archives and aliases.
// Bounds keep a signed but malformed release from consuming unbounded resources.
inline bool update_archive_preflight(const std::string &filename)
{
    std::ifstream in(filename, std::ios::binary | std::ios::ate);
    if (!in)
        return false;
    const auto size = in.tellg();
    if (size < 22 || size > 256 * 1024 * 1024)
        return false;
    std::vector<uint8_t> b(static_cast<size_t>(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char *>(b.data()), size))
        return false;
    auto u16 = [&](size_t p) -> uint32_t { return uint32_t(b[p]) | (uint32_t(b[p + 1]) << 8); };
    auto u32 = [&](size_t p) -> uint32_t { return u16(p) | (u16(p + 2) << 16); };
    size_t e = b.size() - 22;
    const size_t min = e > 65535 ? e - 65535 : 0;
    while (u32(e) != 0x06054b50u)
    {
        if (e == min)
            return false;
        --e;
    }
    if (e + 22 + u16(e + 20) != b.size() || u16(e + 4) || u16(e + 6) || u16(e + 8) != u16(e + 10))
        return false;
    const size_t count = u16(e + 10), end = u32(e + 16) + uint64_t(u32(e + 12));
    size_t p = u32(e + 16);
    if (!count || count > 20000 || end != e || p > end)
        return false;
    std::set<std::string> seen;
    uint64_t expanded = 0;
    auto safe_extra = [&](size_t pos, size_t length)
    {
        const size_t stop = pos + length;
        while (pos < stop)
        {
            if (stop - pos < 4)
                return false;
            const auto type = u16(pos), n = u16(pos + 2);
            pos += 4;
            if (n > stop - pos || (type != 0x5455 && type != 0x7875 && type != 0x000a))
                return false;
            pos += n;
        }
        return pos == stop;
    };
    for (size_t i = 0; i < count; ++i)
    {
        if (p + 46 > end || u32(p) != 0x02014b50u)
            return false;
        const auto flags = u16(p + 8), method = u16(p + 10), n = u16(p + 28), extra = u16(p + 30),
                   comment = u16(p + 32);
        if (p + 46 + n + extra + comment > end || !n || u16(p + 34) || (flags & ~0x80Eu) ||
            (method != 0 && method != 8))
            return false;
        const uint32_t attr = u32(p + 38), mode = (attr >> 16) & 0170000u;
        if ((attr & 0x400u) || (mode && mode != 0100000u && mode != 0040000u))
            return false;
        std::string name(reinterpret_cast<const char *>(b.data() + p + 46), n);
        if (!update_archive_path_allowed(name) || !safe_extra(p + 46 + n, extra))
            return false;
        std::string key = name;
        for (char &c : key)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        if (!seen.insert(key).second)
            return false;
        expanded += u32(p + 24);
        if (expanded > 512ull * 1024 * 1024)
            return false;
        const size_t local = u32(p + 42);
        if (local + 30 > u32(e + 16) || u32(local) != 0x04034b50u || u16(local + 6) != flags ||
            u16(local + 8) != method)
            return false;
        const size_t ln = u16(local + 26), le = u16(local + 28);
        if (ln != n || local + 30 + ln + le > u32(e + 16) ||
            std::string(reinterpret_cast<const char *>(b.data() + local + 30), ln) != name ||
            !safe_extra(local + 30 + ln, le))
            return false;
        if (uint64_t(local) + 30 + ln + le + u32(p + 20) > u32(e + 16))
            return false;
        p += 46 + n + extra + comment;
    }
    return p == end && seen.contains("overedv.exe");
}
} // namespace acv
