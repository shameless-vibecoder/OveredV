#include "acv_share_codes.h"
#include "acv_save_tools_internal.h"
#include <map>
namespace acv {
namespace {
using namespace save_detail;
constexpr size_t design_off = 0x1d170, emblem_off = design_off + 0x5e98;
constexpr size_t secondary_names_off = 0x2d550, secondary_design_off = 0x2d628,
                 secondary_emblem_off = secondary_design_off + 0x5e98;
constexpr size_t build_base = 192 + kShareDesignBytes + 1,
                 build_max = build_base + 4 * (1 + kShareWorgBytes);
constexpr std::array<size_t, 4> weapon_parts = {11, 10, 16, 15};
constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
std::string base64(std::span<const uint8_t> b) {
    std::string out;
    uint32_t acc = 0;
    unsigned bits = 0;
    for (auto c : b) {
        acc = (acc << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out += alphabet[(acc >> bits) & 63];
        }
    }
    if (bits)
        out += alphabet[(acc << (6 - bits)) & 63];
    return out;
}
Bytes unbase64(const std::string &s, size_t maximum) {
    require(s.size() <= ((maximum + 2) / 3) * 4 && s.size() % 4 != 1, "Invalid base64 length");
    Bytes b;
    uint32_t acc = 0;
    unsigned bits = 0;
    for (unsigned char c : s) {
        const char *at = (c != 0) ? std::strchr(alphabet, c) : nullptr;
        require(at != nullptr, "Invalid unpadded base64url");
        acc = (acc << 6) | static_cast<uint32_t>(at - alphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            b.push_back(uint8_t(acc >> bits));
            require(b.size() <= maximum, "Envelope too large");
        }
    }
    require(!bits || (acc & ((1u << bits) - 1)) == 0, "Noncanonical base64 padding bits");
    return b;
}
Bytes rle(std::span<const uint8_t> p) {
    Bytes out;
    size_t i = 0;
    auto run = [&](size_t at) {
        size_t n = 1;
        while (at + n < p.size() && n < 130 && p[at + n] == p[at])
            ++n;
        return n;
    };
    while (i < p.size()) {
        size_t n = run(i);
        if (n >= 3) {
            out.push_back(uint8_t(128 + n - 3));
            out.push_back(p[i]);
            i += n;
        } else {
            size_t start = i;
            i += n;
            while (i < p.size() && i - start < 128) {
                n = run(i);
                if (n >= 3)
                    break;
                i += std::min(n, 128 - (i - start));
            }
            out.push_back(uint8_t(i - start - 1));
            out.insert(out.end(), p.begin() + static_cast<ptrdiff_t>(start),
                       p.begin() + static_cast<ptrdiff_t>(i));
        }
    }
    return out;
}
std::string encode(const char *magic, const Bytes &payload) {
    auto packed = rle(payload);
    bool compressed = packed.size() < payload.size();
    const auto &stored = compressed ? packed : payload;
    Bytes b(magic, magic + 4);
    b.push_back(1);
    b.push_back(compressed ? 1 : 0);
    append_le(b, 1, 2);
    append_le(b, payload.size(), 4);
    append_le(b, stored.size(), 4);
    uint32_t crc = crc32(payload, crc32(b));
    b.insert(b.end(), stored.begin(), stored.end());
    append_le(b, crc, 4);
    return std::string(magic) + "1-" + base64(b);
}
Bytes decode(const std::string &code, const char *magic, size_t minimum, size_t maximum) {
    require(code.starts_with(std::string(magic) + "1-"), "Invalid share-code prefix");
    require(code.size() <= 6 + ((maximum + 22) / 3) * 4, "Share code exceeds size limit");
    Bytes b = unbase64(code.substr(6), maximum + 20);
    require(b.size() >= 20, "Truncated envelope");
    require(std::memcmp(b.data(), magic, 4) == 0 && b[4] == 1 && le16(b.data() + 6) == 1,
            "Invalid magic/version/schema");
    size_t decoded = le32(b.data() + 8), stored = le32(b.data() + 12);
    require(decoded >= minimum && decoded <= maximum && stored == b.size() - 20,
            "Invalid payload length");
    Bytes p;
    p.reserve(decoded);
    if (b[5] == 0) {
        require(stored == decoded, "Raw length mismatch");
        p.assign(b.begin() + 16, b.end() - 4);
    } else if (b[5] == 1) {
        size_t at = 16, stop = 16 + stored;
        while (at < stop) {
            uint8_t token = b[at++];
            size_t n = token < 128 ? size_t(token) + 1 : size_t(token & 127) + 3;
            require(n <= decoded - p.size(), "RLE expands beyond declared length");
            if (token < 128) {
                require(n <= stop - at, "Truncated RLE literals");
                p.insert(p.end(), b.begin() + static_cast<ptrdiff_t>(at),
                         b.begin() + static_cast<ptrdiff_t>(at + n));
                at += n;
            } else {
                require(at < stop, "Truncated RLE repeat");
                p.insert(p.end(), n, b[at++]);
            }
        }
        require(p.size() == decoded, "RLE length mismatch");
    } else
        require(false, "Unsupported share-code codec");
    require(crc32(p, crc32(std::span<const uint8_t>(b.data(), 16))) ==
                le32(b.data() + b.size() - 4),
            "Share-code CRC32 mismatch");
    return p;
}
bool emblem_has_layers(const uint8_t *p) {
    for (size_t i = 0; i < 128; ++i)
        if (be16(p + 0xc + 14 * i + 6))
            return true;
    return false;
}
void clean_emblem(uint8_t *p) {
    p[0xa] = 0;
    if (!emblem_has_layers(p)) {
        std::fill_n(p, 8, uint8_t(0));
        p[0x8] = 0;
        return;
    }
    if (p[0x8] == 0 || p[0x8] == 2)
        p[0x8] = 1;
    // ACV's emblem validity & texture-cache checks require a non-zero 64-bit ID at +0x0
    // when +0xA == 0. Derive a deterministic content-based local ID from the 128 layers
    // so donor account/server IDs never leak and distinct emblems never collide in cache.
    uint32_t h1 = crc32(std::span<const uint8_t>(p + 0xc, kShareEmblemBytes - 0xc), 0x4f56454du);
    uint32_t h2 = crc32(std::span<const uint8_t>(p + 0xc, kShareEmblemBytes - 0xc), 0x31454d42u);
    uint64_t local_id = (uint64_t(h1) << 32) | uint64_t(h2) | 1ull;
    put_be(p, local_id, 8);
}
ShareEmblem local_emblem(ShareEmblem e) {
    clean_emblem(e.data());
    return e;
}
void clean_design(AcBuild &b) {
    for (size_t i = 0; i < 10; ++i)
        clean_emblem(b.design.data() + 0x3f8 + i * 0x710);
    clean_emblem(b.design.data() + 0x5e98);
}
void validate_build(const AcBuild &b) {
    require(utf16_name(b.names.data(), 48) && utf16_name(b.names.data() + 96, 48),
            "Invalid AC UTF-16BE names");
    require(b.tuning.size() <= 4, "Too many tuning records");
    std::set<uint8_t> positions;
    std::map<uint64_t, std::array<uint8_t, kShareWorgBytes>> records;
    for (const auto &r : b.tuning) {
        require(r.uid_position < 4 && positions.insert(r.uid_position).second,
                "Duplicate/invalid UID position");
        uint64_t uid = be64(r.bytes.data() + 8);
        require(uid != 0 && uid == be64(b.design.data() + 0x80 + 8 * r.uid_position),
                "Tuning UID mismatch");
        auto [it, inserted] = records.emplace(uid, r.bytes);
        require(inserted || it->second == r.bytes, "Conflicting tuning records");
        require(r.bytes[0] == 10 && be16(r.bytes.data() + 2) != 0 &&
                    be16(r.bytes.data() + 2) ==
                        be16(b.design.data() + 2 * weapon_parts[r.uid_position]),
                "Tuning category/part mismatch");
    }
    for (uint8_t i = 0; i < 4; ++i)
        require((be64(b.design.data() + 0x80 + 8 * i) != 0) == positions.contains(i),
                "Missing/orphan tuning record");
}
Bytes serialize(AcBuild b) {
    validate_build(b);
    clean_design(b);
    Bytes p(b.names.begin(), b.names.end());
    p.insert(p.end(), b.design.begin(), b.design.end());
    p.push_back(uint8_t(b.tuning.size()));
    for (const auto &r : b.tuning) {
        p.push_back(r.uid_position);
        p.insert(p.end(), r.bytes.begin(), r.bytes.end());
    }
    return p;
}
AcBuild parse_build(const Bytes &p) {
    require(p.size() >= build_base, "Truncated build");
    size_t count = p[build_base - 1];
    require(count <= 4 && p.size() == build_base + count * (1 + kShareWorgBytes),
            "Invalid tuning payload length");
    AcBuild b;
    std::copy_n(p.begin(), 192, b.names.begin());
    std::copy_n(p.begin() + 192, kShareDesignBytes, b.design.begin());
    size_t at = build_base;
    for (size_t i = 0; i < count; ++i) {
        BuildTuningRecord r;
        r.uid_position = p[at++];
        std::copy_n(p.begin() + static_cast<ptrdiff_t>(at), kShareWorgBytes, r.bytes.begin());
        at += kShareWorgBytes;
        b.tuning.push_back(r);
    }
    validate_build(b);
    clean_design(b);
    return b;
}
void validate_paint(const Bytes &b) {
    require(b.size() == 0x1c618 && be16(b.data()) == 0x190, "Invalid PAINT.DAT size/header");
}
size_t slot_offset(int slot) {
    require(slot >= 0 && slot < 64, "Emblem slot must be 0..63");
    return 0x218 + size_t(slot) * 0x710;
}
bool populated(const Bytes &b, int slot) {
    size_t off = slot_offset(slot) + 0xc;
    for (size_t i = 0; i < 128; ++i)
        if (be16(b.data() + off + 14 * i + 6))
            return true;
    return false;
}
fs::path find_gprog(const fs::path &profile) {
    check_ancestors(profile);
    fs::path result;
    for (fs::recursive_directory_iterator it(profile), end; it != end; ++it) {
        const auto &e = *it;
        auto name = lower(e.path().filename().string());
        if (name == "world_backups" || name.find(".bak") != std::string::npos ||
            name.find(".tmp") != std::string::npos) {
            it.disable_recursion_pending();
            continue;
        }
        require(!e.is_symlink(), "Symlink in profile");
        if (name == "gprog.dat") {
            require(result.empty(), "Multiple GPROG.DAT files in profile");
            result = e.path();
        }
    }
    require(!result.empty(), "GPROG.DAT not found in profile");
    return result;
}
void backup_write(const fs::path &file, const Bytes &original, const Bytes &modified) {
    // Never truncate an old .bak or follow a pre-existing link.
    fs::path bak = file;
    bak += ".bak";
    if (fs::exists(fs::symlink_status(bak)))
        bak += "." + unique_suffix();
    write_exclusive(bak, original);
    atomic_write(file, modified);
}
AcBuild extract_build(const Bytes &g) {
    require_valid_gprog(g);
    AcBuild b;
    std::copy_n(g.begin() + 0x1d098, 192, b.names.begin());
    std::copy_n(g.begin() + design_off, kShareDesignBytes, b.design.begin());
    std::map<uint64_t, uint64_t> normalized;
    for (uint8_t i = 0; i < 4; ++i) {
        uint64_t uid = be64(g.data() + design_off + 0x80 + 8 * i);
        if (!uid)
            continue;
        const uint8_t *found = nullptr;
        for (size_t j = 0; j < be32(g.data() + 0x7508); ++j) {
            const uint8_t *record = g.data() + 0x7510 + j * kShareWorgBytes;
            if (be64(record + 8) == uid) {
                require(!found, "Duplicate source WORG UID");
                found = record;
            }
        }
        require(found != nullptr, "Equipped weapon UID missing from WORG");
        auto [it, inserted] = normalized.emplace(uid, normalized.size() + 1);
        (void)inserted;
        BuildTuningRecord record;
        record.uid_position = i;
        std::copy_n(found, kShareWorgBytes, record.bytes.begin());
        put_be(record.bytes.data() + 8, it->second, 8);
        put_be(b.design.data() + 0x80 + 8 * i, it->second, 8);
        b.tuning.push_back(record);
    }
    validate_build(b);
    clean_design(b);
    return b;
}
void apply_build(Bytes &g, const AcBuild &b) {
    require_valid_gprog(g);
    validate_build(b);
    Bytes work = g;
    auto design = b.design;
    uint32_t wc = be32(g.data() + 0x7508), ic = be32(g.data() + 0x27778),
             cap = be32(g.data() + 0x2d54c);
    cap = std::min(cap ? cap : 1500u, 1500u);
    std::set<uint64_t> used;
    for (size_t i = 0; i < wc; ++i)
        used.insert(be64(g.data() + 0x7510 + i * kShareWorgBytes + 8));
    for (size_t i = 0; i < ic; ++i)
        used.insert(be64(g.data() + 0x27780 + i * 16 + 8));
    for (size_t i = 0; i < 4; ++i)
        used.insert(be64(g.data() + design_off + 0x80 + i * 8));
    std::map<uint64_t, uint64_t> remap;
    std::map<uint64_t, uint16_t> parts;
    uint64_t next = 1;
    for (const auto &r : b.tuning) {
        uint64_t donor = be64(r.bytes.data() + 8);
        uint16_t part = be16(b.design.data() + 2 * weapon_parts[r.uid_position]);
        auto old = remap.find(donor);
        uint64_t uid;
        if (old == remap.end()) {
            require(wc < 999 && ic < cap, "Target tuning/inventory capacity exhausted");
            while (used.contains(next)) {
                require(next < std::numeric_limits<uint64_t>::max(), "No weapon UIDs available");
                ++next;
            }
            uid = next;
            used.insert(uid);
            remap[donor] = uid;
            parts[donor] = part;
            uint8_t *record = work.data() + 0x7510 + size_t(wc++) * kShareWorgBytes;
            std::copy(r.bytes.begin(), r.bytes.end(), record);
            put_be(record + 8, uid, 8);
            uint8_t *inv = work.data() + 0x27780 + size_t(ic++) * 16;
            std::copy_n(r.bytes.data(), 16, inv);
            inv[1] |= 0xc0;
            put_be(inv + 8, uid, 8);
        } else {
            uid = old->second;
            require(parts.at(donor) == part, "One tuned UID refers to different parts");
        }
        put_be(design.data() + 0x80 + 8 * r.uid_position, uid, 8);
    }
    // Garage is ordered by category, part ID, UID, as in the existing save
    // editor.
    std::vector<std::array<uint8_t, 16>> inventory(ic);
    for (size_t i = 0; i < ic; ++i)
        std::copy_n(work.data() + 0x27780 + i * 16, 16, inventory[i].begin());
    std::stable_sort(inventory.begin(), inventory.end(), [](const auto &a, const auto &c) {
        if (a[0] != c[0])
            return a[0] < c[0];
        auto ap = be16(a.data() + 2), cp = be16(c.data() + 2);
        return ap != cp ? ap < cp : be64(a.data() + 8) < be64(c.data() + 8);
    });
    for (size_t i = 0; i < ic; ++i)
        std::copy(inventory[i].begin(), inventory[i].end(), work.data() + 0x27780 + i * 16);
    put_be(work.data() + 0x7508, wc, 4);
    put_be(work.data() + 0x27778, ic, 4);
    std::copy(b.names.begin(), b.names.end(), work.begin() + 0x1d098);
    std::copy(design.begin(), design.end(), work.begin() + design_off);
    // Keep the secondary/offline Workshop mirror slot in sync with the active AC.
    std::copy(b.names.begin(), b.names.end(), work.begin() + secondary_names_off);
    std::copy(design.begin(), design.end(), work.begin() + secondary_design_off);
    require_valid_gprog(work);
    g.swap(work);
}
} // namespace
bool encode_emblem_share_code(const ShareEmblem &e, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto v = local_emblem(e);
        *out = encode("OVEM", Bytes(v.begin(), v.end()));
    });
}
bool decode_emblem_share_code(const std::string &s, ShareEmblem *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto p = decode(s, "OVEM", kShareEmblemBytes, kShareEmblemBytes);
        ShareEmblem e;
        std::copy(p.begin(), p.end(), e.begin());
        *out = local_emblem(e);
    });
}
bool encode_ac_build_share_code(const AcBuild &b, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        *out = encode("OVAC", serialize(b));
    });
}
bool decode_ac_build_share_code(const std::string &s, AcBuild *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto b = parse_build(decode(s, "OVAC", build_base, build_max));
        *out = std::move(b);
    });
}
bool read_paint_emblem(const Bytes &b, int slot, ShareEmblem *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        validate_paint(b);
        size_t off = slot_offset(slot);
        ShareEmblem e;
        std::copy_n(b.begin() + static_cast<ptrdiff_t>(off), e.size(), e.begin());
        *out = local_emblem(e);
    });
}
bool write_paint_emblem(Bytes &b, int slot, const ShareEmblem &e, std::string *err) {
    return save_detail::attempt(err, [&] {
        validate_paint(b);
        size_t off = slot_offset(slot);
        auto v = local_emblem(e);
        std::copy(v.begin(), v.end(), b.begin() + static_cast<ptrdiff_t>(off));
    });
}
bool read_equipped_emblem(const Bytes &b, ShareEmblem *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        require_valid_gprog(b);
        ShareEmblem e;
        std::copy_n(b.begin() + emblem_off, e.size(), e.begin());
        *out = local_emblem(e);
    });
}
bool write_equipped_emblem(Bytes &b, const ShareEmblem &e, std::string *err) {
    return save_detail::attempt(err, [&] {
        require_valid_gprog(b);
        auto v = local_emblem(e);
        Bytes copy = b;
        std::copy(v.begin(), v.end(), copy.begin() + emblem_off);
        std::copy(v.begin(), v.end(), copy.begin() + secondary_emblem_off);
        require_valid_gprog(copy);
        b.swap(copy);
    });
}
bool export_ac_build(const Bytes &b, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        *out = encode("OVAC", serialize(extract_build(b)));
    });
}
bool import_ac_build(Bytes &b, const std::string &s, std::string *err) {
    return save_detail::attempt(err, [&] {
        auto build = parse_build(decode(s, "OVAC", build_base, build_max));
        apply_build(b, build);
    });
}
bool export_ac_build(const fs::path &dir, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto b = read_file(find_gprog(dir), 0x38510);
        *out = encode("OVAC", serialize(extract_build(b)));
    });
}
bool import_ac_build(const fs::path &dir, const std::string &s, std::string *err) {
    return save_detail::attempt(err, [&] {
        auto build = parse_build(decode(s, "OVAC", build_base, build_max));
        auto p = find_gprog(dir);
        auto original = read_file(p, 0x38510);
        auto b = original;
        apply_build(b, build);
        backup_write(p, original, b);
    });
}
bool export_paint_emblem(const fs::path &path, int slot, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto b = read_file(path, 0x1c618);
        ShareEmblem e;
        std::string failure;
        require(read_paint_emblem(b, slot, &e, &failure), failure);
        auto v = local_emblem(e);
        *out = encode("OVEM", Bytes(v.begin(), v.end()));
    });
}
bool import_paint_emblem(const fs::path &path, int slot, const std::string &code,
                         std::string *err) {
    return save_detail::attempt(err, [&] {
        ShareEmblem e;
        std::string failure;
        require(decode_emblem_share_code(code, &e, &failure), failure);
        auto original = read_file(path, 0x1c618);
        auto b = original;
        require(write_paint_emblem(b, slot, e, &failure), failure);
        backup_write(path, original, b);
    });
}
bool export_equipped_emblem(const fs::path &dir, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto b = read_file(find_gprog(dir), 0x38510);
        ShareEmblem e;
        std::string failure;
        require(read_equipped_emblem(b, &e, &failure), failure);
        *out = encode("OVEM", Bytes(e.begin(), e.end()));
    });
}
bool import_equipped_emblem(const fs::path &dir, const std::string &code, std::string *err) {
    return save_detail::attempt(err, [&] {
        ShareEmblem e;
        std::string failure;
        require(decode_emblem_share_code(code, &e, &failure), failure);
        auto p = find_gprog(dir);
        auto original = read_file(p, 0x38510);
        auto b = original;
        require(write_equipped_emblem(b, e, &failure), failure);
        backup_write(p, original, b);
    });
}
std::vector<int> list_paint_emblem_slots(const fs::path &path, std::string *err) {
    std::vector<int> out;
    save_detail::attempt(err, [&] {
        auto b = read_file(path, 0x1c618);
        validate_paint(b);
        for (int i = 0; i < 64; ++i)
            if (populated(b, i))
                out.push_back(i);
    });
    return out;
}
int find_first_empty_emblem_slot(const fs::path &path, std::string *err) {
    int result = -1;
    save_detail::attempt(err, [&] {
        auto b = read_file(path, 0x1c618);
        validate_paint(b);
        for (int i = 0; i < 64; ++i)
            if (!populated(b, i)) {
                result = i;
                break;
            }
    });
    return result;
}
} // namespace acv
