#include "acv_update_archive.h"
#include <cassert>
#include <filesystem>
#include <iostream>

namespace
{
using Bytes = std::vector<uint8_t>;
void u16(Bytes &b, uint32_t v)
{
    b.push_back(static_cast<uint8_t>(v & 255));
    b.push_back(static_cast<uint8_t>((v >> 8) & 255));
}
void u32(Bytes &b, uint32_t v)
{
    u16(b, v & 65535);
    u16(b, v >> 16);
}
Bytes archive(const std::string &name = "OveredV.exe", const std::string &local_name = "OveredV.exe",
              uint32_t attrs = 0100644u << 16, const Bytes &extra = {})
{
    Bytes b;
    u32(b, 0x04034b50);
    u16(b, 20);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0);
    u16(b, static_cast<uint32_t>(local_name.size()));
    u16(b, 0);
    b.insert(b.end(), local_name.begin(), local_name.end());
    const uint32_t offset = static_cast<uint32_t>(b.size());
    u32(b, 0x02014b50);
    u16(b, 0x314);
    u16(b, 20);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0);
    u16(b, static_cast<uint32_t>(name.size()));
    u16(b, static_cast<uint32_t>(extra.size()));
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u32(b, attrs);
    u32(b, 0);
    b.insert(b.end(), name.begin(), name.end());
    b.insert(b.end(), extra.begin(), extra.end());
    const uint32_t central_size = static_cast<uint32_t>(b.size()) - offset;
    u32(b, 0x06054b50);
    u16(b, 0);
    u16(b, 0);
    u16(b, 1);
    u16(b, 1);
    u32(b, central_size);
    u32(b, offset);
    u16(b, 0);
    return b;
}
} // namespace
int main()
{
    const auto root = std::filesystem::temp_directory_path() / "acv-update-archive-tests";
    std::filesystem::create_directories(root);
    const auto file = root / "test.zip";
    auto check = [&](const Bytes &bytes, bool accepted)
    {
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.close();
        assert(acv::update_archive_preflight(file.string()) == accepted);
    };
    const Bytes valid = archive();
    check(valid, true);
    for (size_t n = 0; n < valid.size(); ++n)
        check(Bytes(valid.begin(), valid.begin() + n), false);
    check(archive("OveredV.exe", "../evil.exe"), false);
    check(archive("../evil.exe", "../evil.exe"), false);
    check(archive("OveredV.exe", "OveredV.exe", 0120777u << 16), false);        // symlink
    check(archive("OveredV.exe", "OveredV.exe", 0060600u << 16), false);        // block device
    check(archive("OveredV.exe", "OveredV.exe", 0x400), false);                 // Windows reparse
    check(archive("OveredV.exe", "OveredV.exe", 0, {0x75, 0x70, 0, 0}), false); // Unicode path override
    check(archive("OveredV.exe", "OveredV.exe", 0, {1, 0, 0, 0}), false);       // ZIP64
    auto multi = valid;
    multi[multi.size() - 18] = 1;
    check(multi, false);
    auto trailing = valid;
    trailing.push_back(0);
    check(trailing, false);
    check(archive("SDL2.dll", "SDL2.dll"), false); // incomplete release
    for (const char *path : {"bin/a//", "bin/../a", "bin/a:stream", "bin/NUL.txt", "port/gamedata/a",
                             "licenses/portable.txt", "bin/overedv_game.dll"})
        assert(!acv::update_archive_path_allowed(path));
    assert(!acv::update_archive_path_allowed(std::string("bin/a\0b", 7)));
    std::filesystem::remove_all(root);
    std::cout << "PASS: test_acv_update_archive (truncation, paths, local/central mismatch, links, extras)\n";
}
