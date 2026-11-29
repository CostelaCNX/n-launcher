// SPDX-License-Identifier: MIT
#pragma once
#include "nx2link/input.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace nx2link {

enum class ContainerKind { Unknown, Nup, Nsp, Xci };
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
    bool is_update{};
    bool is_dlc{};
    std::string title;
    std::string publisher;
    std::string display_version;
    std::vector<uint8_t> icon;
};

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
