// SPDX-License-Identifier: MIT
#pragma once
#include "nx2link/input.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace nx2link {

enum class ContainerKind { Unknown, Nup, Nsp, Nsz, Xci };
enum class PlatformKind { Unknown, Switch1, Switch2 };

struct KeySet {
    bool has_header_key{};
    std::array<uint8_t, 32> header_key{};
    std::map<uint8_t, std::array<uint8_t, 16>> kak_app;
    std::map<uint8_t, std::array<uint8_t, 16>> titlekek;
};

struct Sw1Metadata {
    ContainerKind container{ContainerKind::Unknown};
    PlatformKind platform{PlatformKind::Unknown};
    uint64_t title_id{};
    uint64_t base_title_id{};
    uint64_t save_size{};
    uint64_t journal_size{};
    bool is_update{};
    bool is_dlc{};
    std::string title;
    std::string publisher;
    std::string display_version;
    std::vector<uint8_t> icon;
};

struct Sw1ExtractInfo {
    uint64_t title_id{};
    int kind{1};       // 1 = SW1 64-bit, 2 = SW2 native, 4 = SW1 32-bit
    int aspace{-1};    // address space bits (1..3) from main.npdm
    uint64_t save_size{};
    uint64_t journal_size{};
    bool romfs_is_dir{};
    uint8_t npdm_flags{};
    uint32_t sys_res_mb{};
    std::string special_svcs; // e.g. "bt,btm:u"
    std::string title;
    std::string publisher;
    std::string version;
};

using Sw1Progress = std::function<void(const std::string&, double)>;

// Extracts single or split (00, 01, ...) NSP/NSZ/XCI into out_dir (exefs/ + romfs.bin or loose romfs/ for >=4GiB FAT32).
// If update_input is provided (single or split update NSP), uses the update's ExeFS and applies its BKTR patch over base RomFS.
// If out_dir/info.txt already exists and force_reextract is false, reuses the extracted game folder immediately.
bool extract_sw1_for_layered(const Input& input, const KeySet& keys, const std::filesystem::path& out_dir,
                             Sw1ExtractInfo& info, const Sw1Progress& progress, std::string& error,
                             const Input* update_input = nullptr, bool force_reextract = false);

// Extracts a single or split (00, 01, ...) 01... NUP (Switch 1 or nvdrv-based Switch 2 Edition) into out_dir
// (exefs/ + stubs + romfs.bin + info.txt) for LayeredFS launching. Does not require prod.keys.
bool extract_nup_for_layered(const Input& input, const std::filesystem::path& out_dir,
                             Sw1ExtractInfo& info, const Sw1Progress& progress, std::string& error,
                             bool force_reextract = false);

// Reads an already-extracted game folder (info.txt + main.npdm fallback for NPDM requirements).
bool read_extracted_sw1_info(const std::filesystem::path& game_dir, Sw1ExtractInfo& info);
// Human-readable one-line summary of donor requirements for the Donor Picker UI.
std::string format_sw1_donor_reqs(const Sw1ExtractInfo& info, bool english);

ContainerKind detect_container_kind(const std::string& filename);
PlatformKind classify_title_id(uint64_t title_id);

// Loads prod.keys from path (key = hex lines). Returns false with error if unreadable or missing header_key.
bool load_prod_keys(const std::filesystem::path& path, KeySet& out, std::string& error);
// Tries /switch/prod.keys then /switch/n-launcher/prod.keys under card_root.
bool load_default_prod_keys(const std::string& card_root, KeySet& out, std::string& found_path, std::string& error);

// Parses single or split (00, 01, ...) NSP/XCI via Input and extracts Switch 1/2 metadata, NACP title/version and icon.
bool read_sw1_metadata(const Input& input, const KeySet& keys, Sw1Metadata& out, std::string& error);

// Portable AES-128 primitives exposed for unit testing (ECB, Nintendo XTS, CTR).
void aes128_ecb_decrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void aes128_ecb_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void aes128_xts_decrypt(const uint8_t key[32], uint64_t start_sector, uint8_t* data, size_t size);
void aes128_ctr_crypt(const uint8_t key[16], const uint8_t iv[16], uint8_t* data, size_t size);

} // namespace nx2link
