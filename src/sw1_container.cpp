// SPDX-License-Identifier: MIT
#include "nx2link/sw1_container.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

namespace nx2link {
namespace {

uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint64_t rd64(const uint8_t* p) { return uint64_t(rd32(p)) | uint64_t(rd32(p + 4)) << 32; }

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return s;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) ++a;
    return s.substr(a);
}

bool parse_hex(const std::string& hex, uint8_t* out, size_t bytes) {
    if (hex.size() != bytes * 2) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < bytes; ++i) {
        int hi = nib(hex[i * 2]), lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = uint8_t((hi << 4) | lo);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Portable AES-128 (FIPS-197)
constexpr uint8_t kSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};
constexpr uint8_t kInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};
constexpr uint8_t kRcon[11] = {0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};

uint8_t xtime(uint8_t x) { return uint8_t((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1) r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}

void key_expand(const uint8_t key[16], uint8_t rk[176]) {
    std::memcpy(rk, key, 16);
    for (int i = 4; i < 44; ++i) {
        uint8_t t[4];
        std::memcpy(t, rk + (i - 1) * 4, 4);
        if (i % 4 == 0) {
            uint8_t u = t[0];
            t[0] = kSbox[t[1]] ^ kRcon[i / 4];
            t[1] = kSbox[t[2]];
            t[2] = kSbox[t[3]];
            t[3] = kSbox[u];
        }
        for (int j = 0; j < 4; ++j) rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
    }
}

void add_rk(uint8_t s[16], const uint8_t* rk) {
    for (int i = 0; i < 16; ++i) s[i] ^= rk[i];
}

// ---------------------------------------------------------------------------
// Container / RomFS helpers
struct Entry {
    std::string name;
    uint64_t offset{};
    uint64_t size{};
};

bool read_pfs0(const Input& in, uint64_t base, uint64_t limit, std::vector<Entry>& out) {
    if (limit < 0x10) return false;
    auto hdr = in.read(base, 0x10);
    if (std::memcmp(hdr.data(), "PFS0", 4) != 0) return false;
    const uint32_t count = rd32(hdr.data() + 4);
    const uint32_t str_size = rd32(hdr.data() + 8);
    if (count == 0 || count > 4096 || str_size > (4u << 20)) return false;
    const uint64_t table_size = uint64_t(count) * 0x18;
    const uint64_t data_base = 0x10 + table_size + str_size;
    if (data_base > limit) return false;
    auto table = in.read(base + 0x10, size_t(table_size + str_size));
    const uint8_t* strings = table.data() + table_size;
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = table.data() + i * 0x18;
        const uint64_t off = rd64(e);
        const uint64_t sz = rd64(e + 8);
        const uint32_t name_off = rd32(e + 16);
        if (name_off >= str_size || data_base + off > limit || sz > limit - (data_base + off)) continue;
        size_t len = 0;
        while (name_off + len < str_size && strings[name_off + len] != 0) ++len;
        out.push_back({std::string(reinterpret_cast<const char*>(strings + name_off), len), base + data_base + off, sz});
    }
    return !out.empty();
}

bool read_hfs0(const Input& in, uint64_t base, uint64_t limit, std::vector<Entry>& out) {
    if (limit < 0x10) return false;
    auto hdr = in.read(base, 0x10);
    if (std::memcmp(hdr.data(), "HFS0", 4) != 0) return false;
    const uint32_t count = rd32(hdr.data() + 4);
    const uint32_t str_size = rd32(hdr.data() + 8);
    if (count == 0 || count > 4096 || str_size > (4u << 20)) return false;
    const uint64_t table_size = uint64_t(count) * 0x40;
    const uint64_t data_base = 0x10 + table_size + str_size;
    if (data_base > limit) return false;
    auto table = in.read(base + 0x10, size_t(table_size + str_size));
    const uint8_t* strings = table.data() + table_size;
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = table.data() + i * 0x40;
        const uint64_t off = rd64(e);
        const uint64_t sz = rd64(e + 8);
        const uint32_t name_off = rd32(e + 16);
        if (name_off >= str_size || data_base + off > limit || sz > limit - (data_base + off)) continue;
        size_t len = 0;
        while (name_off + len < str_size && strings[name_off + len] != 0) ++len;
        out.push_back({std::string(reinterpret_cast<const char*>(strings + name_off), len), base + data_base + off, sz});
    }
    return !out.empty();
}

void read_ctr_range(const Input& in, uint64_t nca_base, uint64_t rel_off, const uint8_t key[16],
                    const uint8_t upper_ctr[8], uint8_t* dst, size_t size) {
    const uint64_t aligned = rel_off & ~15ull;
    const size_t skip = size_t(rel_off - aligned);
    const size_t total = ((skip + size) + 15) & ~size_t(15);
    std::vector<uint8_t> tmp(total);
    in.read(nca_base + aligned, tmp.data(), total);
    uint8_t iv[16]{};
    // Nintendo NCA CTR: upper 8 bytes are big-endian generation/ctr from FS header +0x140 (stored LE in header -> reversed)
    for (int i = 0; i < 8; ++i) iv[i] = upper_ctr[7 - i];
    const uint64_t blk = aligned >> 4;
    for (int i = 0; i < 8; ++i) iv[8 + i] = uint8_t(blk >> (56 - i * 8));
    aes128_ctr_crypt(key, iv, tmp.data(), total);
    std::memcpy(dst, tmp.data() + skip, size);
}

void parse_nacp(const std::vector<uint8_t>& nacp, Sw1Metadata& out) {
    if (nacp.size() < 0x3070) return;
    // Prefer English/AmericanEnglish (0), then British (1), then any non-empty language slot (0..15).
    for (unsigned lang = 0; lang < 16; ++lang) {
        const uint8_t* slot = nacp.data() + lang * 0x300;
        size_t tlen = 0;
        while (tlen < 0x200 && slot[tlen] != 0) ++tlen;
        if (tlen > 0) {
            out.title.assign(reinterpret_cast<const char*>(slot), tlen);
            size_t plen = 0;
            while (plen < 0x100 && slot[0x200 + plen] != 0) ++plen;
            out.publisher.assign(reinterpret_cast<const char*>(slot + 0x200), plen);
            break;
        }
    }
    size_t vlen = 0;
    while (vlen < 0x10 && nacp[0x3060 + vlen] != 0) ++vlen;
    out.display_version.assign(reinterpret_cast<const char*>(nacp.data() + 0x3060), vlen);
}

bool extract_control_romfs(const Input& in, uint64_t nca_base, const uint8_t hdr[0xC00],
                           const uint8_t body_key[16], Sw1Metadata& out) {
    // Section 0 table entry at +0x240, FS header 0 at +0x400
    const uint32_t media_start = rd32(hdr + 0x240);
    const uint32_t media_end = rd32(hdr + 0x244);
    if (media_end <= media_start) return false;
    const uint64_t sec_off = uint64_t(media_start) * 0x200;
    const uint8_t* fsh = hdr + 0x400;
    if (fsh[2] != 0) return false; // 0 = RomFS
    // IVFC header starts at fsh + 0x08; magic "IVFC"
    if (std::memcmp(fsh + 0x08, "IVFC", 4) != 0) return false;
    // Level 6 (data level, index 5) starts at fsh + 0x08 + 0x18 + 5 * 0x18 = fsh + 0x98
    const uint64_t romfs_rel = rd64(fsh + 0x98);
    const uint64_t romfs_size = rd64(fsh + 0xA0);
    if (romfs_size < 0x50) return false;
    const uint8_t* upper_ctr = fsh + 0x140;
    const uint64_t romfs_off = sec_off + romfs_rel;

    uint8_t rhead[0x50]{};
    read_ctr_range(in, nca_base, romfs_off, body_key, upper_ctr, rhead, sizeof(rhead));
    if (rd64(rhead) != 0x50) return false;
    const uint64_t file_meta_off = rd64(rhead + 0x38);
    const uint64_t file_meta_size = rd64(rhead + 0x40);
    const uint64_t file_data_off = rd64(rhead + 0x48);
    if (file_meta_size == 0 || file_meta_size > (2u << 20)) return false;

    std::vector<uint8_t> files(static_cast<size_t>(file_meta_size));
    read_ctr_range(in, nca_base, romfs_off + file_meta_off, body_key, upper_ctr, files.data(), files.size());

    // Walk all file entries in RomFS file metadata table
    uint64_t best_icon_off = 0, best_icon_size = 0;
    int best_icon_prio = 999;
    bool got_nacp = false;
    for (size_t pos = 0; pos + 0x20 <= files.size();) {
        const uint8_t* e = files.data() + pos;
        const uint64_t foff = rd64(e + 0x08);
        const uint64_t fsize = rd64(e + 0x10);
        const uint32_t nlen = rd32(e + 0x1C);
        const size_t step = (0x20 + nlen + 3) & ~size_t(3);
        if (pos + 0x20 + nlen > files.size() || step == 0) break;
        const std::string name(reinterpret_cast<const char*>(e + 0x20), nlen);
        const std::string low = lower_ascii(name);
        if (low == "control.nacp" && fsize >= 0x4000 && fsize <= 0x10000) {
            std::vector<uint8_t> nacp(static_cast<size_t>(fsize));
            read_ctr_range(in, nca_base, romfs_off + file_data_off + foff, body_key, upper_ctr, nacp.data(), nacp.size());
            parse_nacp(nacp, out);
            got_nacp = true;
        } else if (low.rfind("icon_", 0) == 0 && low.size() > 9 && low.substr(low.size() - 4) == ".dat" &&
                   fsize >= 64 && fsize <= (512u << 10)) {
            int prio = (low == "icon_americanenglish.dat") ? 0 : (low == "icon_britishenglish.dat" ? 1 : 2);
            if (prio < best_icon_prio) {
                best_icon_prio = prio;
                best_icon_off = foff;
                best_icon_size = fsize;
            }
        }
        pos += step;
    }
    if (best_icon_size > 0) {
        out.icon.resize(size_t(best_icon_size));
        read_ctr_range(in, nca_base, romfs_off + file_data_off + best_icon_off, body_key, upper_ctr, out.icon.data(), out.icon.size());
    }
    return got_nacp;
}

} // namespace

void aes128_ecb_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    uint8_t rk[176], s[16];
    key_expand(key, rk);
    std::memcpy(s, in, 16);
    add_rk(s, rk);
    for (int r = 1; r <= 10; ++r) {
        for (int i = 0; i < 16; ++i) s[i] = kSbox[s[i]];
        uint8_t t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
        if (r < 10) {
            for (int c = 0; c < 4; ++c) {
                uint8_t* col = s + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                uint8_t x = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= x ^ xtime(a0 ^ a1);
                col[1] ^= x ^ xtime(a1 ^ a2);
                col[2] ^= x ^ xtime(a2 ^ a3);
                col[3] ^= x ^ xtime(a3 ^ a0);
            }
        }
        add_rk(s, rk + r * 16);
    }
    std::memcpy(out, s, 16);
}

void aes128_ecb_decrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    uint8_t rk[176], s[16];
    key_expand(key, rk);
    std::memcpy(s, in, 16);
    add_rk(s, rk + 160);
    for (int r = 9; r >= 0; --r) {
        uint8_t t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        for (int i = 0; i < 16; ++i) s[i] = kInvSbox[s[i]];
        add_rk(s, rk + r * 16);
        if (r > 0) {
            for (int c = 0; c < 4; ++c) {
                uint8_t* col = s + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
                col[1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
                col[2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
                col[3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
            }
        }
    }
    std::memcpy(out, s, 16);
}

void aes128_xts_decrypt(const uint8_t key[32], uint64_t start_sector, uint8_t* data, size_t size) {
    constexpr size_t kSector = 0x200;
    for (size_t off = 0; off + kSector <= size; off += kSector, ++start_sector) {
        uint8_t tweak[16]{};
        // Nintendo AES-XTS uses big-endian sector index in the last 8 bytes of the tweak.
        for (int i = 0; i < 8; ++i) tweak[8 + i] = uint8_t(start_sector >> (56 - i * 8));
        aes128_ecb_encrypt_block(key + 16, tweak, tweak);
        for (size_t b = 0; b < kSector; b += 16) {
            uint8_t buf[16];
            for (int i = 0; i < 16; ++i) buf[i] = data[off + b + i] ^ tweak[i];
            aes128_ecb_decrypt_block(key, buf, buf);
            for (int i = 0; i < 16; ++i) data[off + b + i] = buf[i] ^ tweak[i];
            uint8_t carry = 0;
            for (int i = 0; i < 16; ++i) {
                uint8_t next = (tweak[i] >> 7) & 1;
                tweak[i] = uint8_t((tweak[i] << 1) | carry);
                carry = next;
            }
            if (carry) tweak[0] ^= 0x87;
        }
    }
}

void aes128_ctr_crypt(const uint8_t key[16], const uint8_t iv_in[16], uint8_t* data, size_t size) {
    uint8_t ctr[16];
    std::memcpy(ctr, iv_in, 16);
    for (size_t off = 0; off < size; off += 16) {
        uint8_t ks[16];
        aes128_ecb_encrypt_block(key, ctr, ks);
        const size_t n = std::min<size_t>(16, size - off);
        for (size_t i = 0; i < n; ++i) data[off + i] ^= ks[i];
        for (int i = 15; i >= 0; --i) {
            if (++ctr[i] != 0) break;
        }
    }
}

ContainerKind detect_container_kind(const std::string& filename) {
    const std::string low = lower_ascii(filename);
    auto ends = [&](const char* ext) {
        const size_t n = std::strlen(ext);
        return low.size() >= n && low.compare(low.size() - n, n, ext) == 0;
    };
    if (ends(".nup")) return ContainerKind::Nup;
    if (ends(".nsp")) return ContainerKind::Nsp;
    if (ends(".xci")) return ContainerKind::Xci;
    return ContainerKind::Unknown;
}

PlatformKind classify_title_id(uint64_t title_id) {
    const uint8_t top = uint8_t(title_id >> 56);
    if (top == 0x01) return PlatformKind::Switch1;
    if (top == 0x04) return PlatformKind::Switch2;
    return PlatformKind::Unknown;
}

bool load_prod_keys(const std::filesystem::path& path, KeySet& out, std::string& error) {
    out = {};
    std::ifstream in(path);
    if (!in) {
        error = "prod.keys não encontrado";
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = lower_ascii(trim(line.substr(0, eq)));
        const std::string v = trim(line.substr(eq + 1));
        if (k == "header_key") {
            if (parse_hex(v, out.header_key.data(), 32)) out.has_header_key = true;
        } else if (k.rfind("key_area_key_application_", 0) == 0 && k.size() == 27) {
            uint8_t idx = 0;
            std::array<uint8_t, 16> val{};
            if (parse_hex(k.substr(25), &idx, 1) && parse_hex(v, val.data(), 16)) out.kak_app[idx] = val;
        } else if (k.rfind("titlekek_", 0) == 0 && k.size() == 11) {
            uint8_t idx = 0;
            std::array<uint8_t, 16> val{};
            if (parse_hex(k.substr(9), &idx, 1) && parse_hex(v, val.data(), 16)) out.titlekek[idx] = val;
        }
    }
    if (!out.has_header_key) {
        error = "prod.keys sem header_key";
        return false;
    }
    return true;
}

bool load_default_prod_keys(const std::string& card_root, KeySet& out, std::string& found_path, std::string& error) {
    for (const char* rel : {"/switch/prod.keys", "/switch/n-launcher/prod.keys"}) {
        const std::string full = card_root + rel;
        std::string err;
        if (load_prod_keys(std::filesystem::u8path(full), out, err)) {
            found_path = rel;
            return true;
        }
    }
    error = "Coloque prod.keys em /switch/prod.keys";
    return false;
}

bool read_sw1_metadata(const Input& input, const KeySet& keys, Sw1Metadata& out, std::string& error) {
    out = {};
    if (input.size() < 0x200) {
        error = "Arquivo muito pequeno";
        return false;
    }
    std::vector<Entry> entries;
    auto probe = input.read(0, 0x200);
    if (std::memcmp(probe.data(), "PFS0", 4) == 0) {
        out.container = ContainerKind::Nsp;
        if (!read_pfs0(input, 0, input.size(), entries)) {
            error = "Tabela PFS0 inválida";
            return false;
        }
    } else if (std::memcmp(probe.data() + 0x100, "HEAD", 4) == 0) {
        out.container = ContainerKind::Xci;
        const uint64_t hfs_off = rd64(probe.data() + 0x130);
        const uint64_t hfs_sz = rd64(probe.data() + 0x138);
        if (hfs_off >= input.size() || hfs_sz == 0 || hfs_sz > input.size() - hfs_off) {
            error = "Cabeçalho XCI inválido";
            return false;
        }
        std::vector<Entry> parts;
        if (!read_hfs0(input, hfs_off, input.size() - hfs_off, parts)) {
            error = "Partição raiz HFS0 inválida";
            return false;
        }
        bool found_secure = false;
        for (const auto& p : parts) {
            if (lower_ascii(p.name) == "secure") {
                found_secure = read_hfs0(input, p.offset, p.size, entries);
                break;
            }
        }
        if (!found_secure) {
            error = "Partição secure não encontrada no XCI";
            return false;
        }
    } else {
        error = "Formato não reconhecido (esperado NSP/PFS0 ou XCI)";
        return false;
    }

    if (!keys.has_header_key) {
        error = "Coloque prod.keys em /switch/prod.keys";
        return false;
    }

    // Collect tickets (rights_id -> encrypted 16-byte title key)
    std::map<std::array<uint8_t, 16>, std::array<uint8_t, 16>> tickets;
    for (const auto& e : entries) {
        const std::string low = lower_ascii(e.name);
        if (low.size() > 4 && low.substr(low.size() - 4) == ".tik" && e.size >= 0x2C0 && e.size <= 0x4000) {
            auto tik = input.read(e.offset, 0x2C0);
            std::array<uint8_t, 16> rid{}, tkey{};
            std::memcpy(tkey.data(), tik.data() + 0x180, 16);
            std::memcpy(rid.data(), tik.data() + 0x2A0, 16);
            tickets[rid] = tkey;
        }
    }

    bool found_any_nca = false;
    bool got_control = false;
    for (const auto& e : entries) {
        const std::string low = lower_ascii(e.name);
        if (low.size() <= 4 || low.substr(low.size() - 4) != ".nca" || e.size < 0xC00) continue;
        auto hdr = input.read(e.offset, 0xC00);
        aes128_xts_decrypt(keys.header_key.data(), 0, hdr.data(), hdr.size());
        if (std::memcmp(hdr.data() + 0x200, "NCA3", 4) != 0 && std::memcmp(hdr.data() + 0x200, "NCA2", 4) != 0) continue;
        found_any_nca = true;
        const uint8_t content_type = hdr[0x205];
        const uint64_t tid = rd64(hdr.data() + 0x210);
        if (tid != 0 && (out.title_id == 0 || content_type == 0 || content_type == 2)) {
            out.title_id = tid;
            out.base_title_id = tid & ~0xFFFull;
            out.is_update = (tid & 0xFFFull) == 0x800;
            out.is_dlc = (tid & 0xFFFull) != 0 && !out.is_update;
            out.platform = classify_title_id(out.base_title_id);
        }
        if (content_type == 2 && !got_control) {
            uint8_t key_gen = hdr[0x206];
            if (hdr[0x220] > key_gen) key_gen = hdr[0x220];
            if (key_gen > 0) --key_gen;
            std::array<uint8_t, 16> rid{};
            std::memcpy(rid.data(), hdr.data() + 0x230, 16);
            bool has_rights = false;
            for (uint8_t b : rid) has_rights |= (b != 0);
            uint8_t body_key[16]{};
            bool have_key = false;
            if (has_rights) {
                auto tk_it = tickets.find(rid);
                auto kek_it = keys.titlekek.find(key_gen);
                if (tk_it != tickets.end() && kek_it != keys.titlekek.end()) {
                    aes128_ecb_decrypt_block(kek_it->second.data(), tk_it->second.data(), body_key);
                    have_key = true;
                }
            } else {
                auto kak_it = keys.kak_app.find(key_gen);
                if (kak_it != keys.kak_app.end()) {
                    aes128_ecb_decrypt_block(kak_it->second.data(), hdr.data() + 0x320, body_key);
                    have_key = true;
                }
            }
            if (have_key) {
                got_control = extract_control_romfs(input, e.offset, hdr.data(), body_key, out);
            }
        }
    }
    if (!found_any_nca) {
        error = "Nenhum NCA válido (verifique prod.keys)";
        return false;
    }
    return true;
}

} // namespace nx2link
