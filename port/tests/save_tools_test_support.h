#pragma once
#include "acv_save_tools_internal.h"
#include <cassert>
#include <iostream>
namespace save_test {
using namespace acv::save_detail;
inline void put32(Bytes &b, size_t p, uint32_t v) {
    for (size_t i = 0; i < 4; ++i)
        b[p + i] = uint8_t(v >> (8 * i));
}
inline Bytes valid_gprog() {
    Bytes b(0x38510);
    std::memcpy(b.data() + 0x7500, "WORG", 4);
    put_be(b.data() + 0x7504, 0x9000, 4);
    put_be(b.data() + 0x2d54c, 1500, 4);
    return b;
}
inline void write(const fs::path &p, const Bytes &b) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(b.data()), static_cast<std::streamsize>(b.size()));
    assert(bool(f));
}
inline void write(const fs::path &p, const std::string &s) { write(p, Bytes(s.begin(), s.end())); }
struct Temp {
    fs::path root = fs::temp_directory_path() / ("acv-save-tools-test-" + unique_suffix());
    Temp() { assert(fs::create_directory(root)); }
    ~Temp() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};
// Tiny test fixture builder. Intentionally permits adversarial names and
// attributes.
struct ZipEntry {
    std::string name;
    Bytes data;
    uint32_t attr = 0100600u << 16;
};
inline Bytes zip(const std::vector<ZipEntry> &entries) {
    Bytes b;
    std::vector<uint32_t> offsets;
    for (const auto &e : entries) {
        offsets.push_back(static_cast<uint32_t>(b.size()));
        append_le(b, 0x04034b50, 4);
        append_le(b, 20, 2);
        append_le(b, 0, 8);
        append_le(b, crc32(e.data), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.name.size(), 2);
        append_le(b, 0, 2);
        b.insert(b.end(), e.name.begin(), e.name.end());
        b.insert(b.end(), e.data.begin(), e.data.end());
    }
    size_t cd = b.size();
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto &e = entries[i];
        append_le(b, 0x02014b50, 4);
        append_le(b, 0x314, 2);
        append_le(b, 20, 2);
        append_le(b, 0, 8);
        append_le(b, crc32(e.data), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.name.size(), 2);
        append_le(b, 0, 8);
        append_le(b, e.attr, 4);
        append_le(b, offsets[i], 4);
        b.insert(b.end(), e.name.begin(), e.name.end());
    }
    size_t len = b.size() - cd;
    append_le(b, 0x06054b50, 4);
    append_le(b, 0, 4);
    append_le(b, entries.size(), 2);
    append_le(b, entries.size(), 2);
    append_le(b, len, 4);
    append_le(b, cd, 4);
    append_le(b, 0, 2);
    return b;
}
inline std::vector<ZipEntry> unzip_fixture(const Bytes &b) {
    std::vector<ZipEntry> result;
    size_t p = 0;
    while (le32(b.data() + p) == 0x04034b50) {
        size_t n = le16(b.data() + p + 26), size = le32(b.data() + p + 22), at = p + 30 + n;
        result.push_back({std::string(b.begin() + static_cast<ptrdiff_t>(p + 30),
                                      b.begin() + static_cast<ptrdiff_t>(at)),
                          Bytes(b.begin() + static_cast<ptrdiff_t>(at),
                                b.begin() + static_cast<ptrdiff_t>(at + size))});
        p = at + size;
    }
    return result;
}
inline std::string b64(const Bytes &b) {
    constexpr char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string s;
    for (size_t i = 0; i < b.size(); i += 3) {
        uint32_t v = uint32_t(b[i]) << 16;
        if (i + 1 < b.size())
            v |= uint32_t(b[i + 1]) << 8;
        if (i + 2 < b.size())
            v |= b[i + 2];
        s += chars[(v >> 18) & 63];
        s += chars[(v >> 12) & 63];
        if (i + 1 < b.size())
            s += chars[(v >> 6) & 63];
        if (i + 2 < b.size())
            s += chars[v & 63];
    }
    return s;
}
inline Bytes unb64(const std::string &s) {
    constexpr char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    Bytes b;
    uint32_t v = 0;
    unsigned bits = 0;
    for (char c : s) {
        const char *q = std::strchr(chars, c);
        assert(q);
        v = (v << 6) | uint32_t(q - chars);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            b.push_back(uint8_t(v >> bits));
        }
    }
    return b;
}
inline std::string envelope(const std::string &magic, uint8_t codec, size_t decoded,
                            const Bytes &payload) {
    Bytes b(magic.begin(), magic.end());
    b.push_back(1);
    b.push_back(codec);
    append_le(b, 1, 2);
    append_le(b, decoded, 4);
    append_le(b, payload.size(), 4);
    uint32_t crc = crc32(payload, crc32(b));
    b.insert(b.end(), payload.begin(), payload.end());
    append_le(b, crc, 4);
    return magic + "1-" + b64(b);
}
} // namespace save_test
