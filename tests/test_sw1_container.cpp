// SPDX-License-Identifier: MIT
#include "nx2link/sw1_container.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

using namespace nx2link;
namespace fs = std::filesystem;

namespace {

void wr32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v >> 16); p[3] = uint8_t(v >> 24);
}
void wr64(uint8_t* p, uint64_t v) { wr32(p, uint32_t(v)); wr32(p + 4, uint32_t(v >> 32)); }

void aes128_xts_encrypt(const uint8_t key[32], uint64_t start_sector, uint8_t* data, size_t size) {
    constexpr size_t kSector = 0x200;
    for (size_t off = 0; off + kSector <= size; off += kSector, ++start_sector) {
        uint8_t tweak[16]{};
        for (int i = 0; i < 8; ++i) tweak[8 + i] = uint8_t(start_sector >> (56 - i * 8));
        aes128_ecb_encrypt_block(key + 16, tweak, tweak);
        for (size_t b = 0; b < kSector; b += 16) {
            uint8_t buf[16];
            for (int i = 0; i < 16; ++i) buf[i] = data[off + b + i] ^ tweak[i];
            aes128_ecb_encrypt_block(key, buf, buf);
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

std::vector<uint8_t> make_synthetic_control_nca(const uint8_t header_key[32], const uint8_t kak0[16],
                                                uint64_t title_id, const std::string& title, const std::string& version) {
    const uint8_t body_key[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    // Build minimal RomFS containing control.nacp (0x4000) and icon_AmericanEnglish.dat (128 bytes)
    std::vector<uint8_t> nacp(0x4000, 0);
    std::memcpy(nacp.data(), title.c_str(), title.size());
    std::memcpy(nacp.data() + 0x200, "Synthetic Studio", 16);
    std::memcpy(nacp.data() + 0x3060, version.c_str(), version.size());
    std::vector<uint8_t> icon(128, 0xAA);
    icon[0] = 0xFF; icon[1] = 0xD8; icon[2] = 0xFF;

    // File metadata table: two entries
    std::vector<uint8_t> fmeta;
    auto add_file = [&](const std::string& name, uint64_t off, uint64_t sz) {
        size_t base = fmeta.size();
        size_t rec = (0x20 + name.size() + 3) & ~size_t(3);
        fmeta.resize(base + rec, 0);
        wr64(fmeta.data() + base + 0x08, off);
        wr64(fmeta.data() + base + 0x10, sz);
        wr32(fmeta.data() + base + 0x1C, uint32_t(name.size()));
        std::memcpy(fmeta.data() + base + 0x20, name.data(), name.size());
    };
    add_file("control.nacp", 0, nacp.size());
    add_file("icon_AmericanEnglish.dat", nacp.size(), icon.size());

    std::vector<uint8_t> romfs(0x50 + fmeta.size() + nacp.size() + icon.size(), 0);
    wr64(romfs.data() + 0x00, 0x50);
    wr64(romfs.data() + 0x38, 0x50);
    wr64(romfs.data() + 0x40, fmeta.size());
    wr64(romfs.data() + 0x48, 0x50 + fmeta.size());
    std::memcpy(romfs.data() + 0x50, fmeta.data(), fmeta.size());
    std::memcpy(romfs.data() + 0x50 + fmeta.size(), nacp.data(), nacp.size());
    std::memcpy(romfs.data() + 0x50 + fmeta.size() + nacp.size(), icon.data(), icon.size());
    size_t romfs_aligned = (romfs.size() + 0x1FF) & ~size_t(0x1FF);
    romfs.resize(romfs_aligned, 0);

    // NCA: 0xC00 header + RomFS at 0xC00 (media_start = 6)
    std::vector<uint8_t> nca(0xC00 + romfs.size(), 0);
    std::memcpy(nca.data() + 0x200, "NCA3", 4);
    nca[0x205] = 2; // Control
    nca[0x206] = 0; // key_gen 0
    wr64(nca.data() + 0x210, title_id);
    wr32(nca.data() + 0x240, 6); // media_start = 0xC00 / 0x200
    wr32(nca.data() + 0x244, uint32_t((0xC00 + romfs.size()) / 0x200));
    aes128_ecb_encrypt_block(kak0, body_key, nca.data() + 0x320);

    uint8_t* fsh = nca.data() + 0x400;
    fsh[2] = 0; // RomFS
    fsh[4] = 3; // CTR
    std::memcpy(fsh + 0x08, "IVFC", 4);
    wr64(fsh + 0x90, 0); // level 5 data offset = 0
    wr64(fsh + 0x98, romfs.size());
    uint8_t upper_ctr[8] = {0x11,0x22,0x33,0x44,0x00,0x00,0x00,0x01};
    std::memcpy(fsh + 0x140, upper_ctr, 8);

    // Encrypt RomFS with CTR
    uint8_t iv[16]{};
    for (int i = 0; i < 8; ++i) iv[i] = upper_ctr[7 - i];
    uint64_t blk = 0xC00 >> 4;
    for (int i = 0; i < 8; ++i) iv[8 + i] = uint8_t(blk >> (56 - i * 8));
    aes128_ctr_crypt(body_key, iv, romfs.data(), romfs.size());
    std::memcpy(nca.data() + 0xC00, romfs.data(), romfs.size());

    // Encrypt NCA header with XTS
    aes128_xts_encrypt(header_key, 0, nca.data(), 0xC00);
    return nca;
}

std::vector<uint8_t> wrap_pfs0(const std::string& name, const std::vector<uint8_t>& blob) {
    size_t str_sz = (name.size() + 1 + 15) & ~size_t(15);
    std::vector<uint8_t> out(0x10 + 0x18 + str_sz + blob.size(), 0);
    std::memcpy(out.data(), "PFS0", 4);
    wr32(out.data() + 4, 1);
    wr32(out.data() + 8, uint32_t(str_sz));
    wr64(out.data() + 0x10, 0);
    wr64(out.data() + 0x18, blob.size());
    wr32(out.data() + 0x20, 0);
    std::memcpy(out.data() + 0x28, name.data(), name.size());
    std::memcpy(out.data() + 0x28 + str_sz, blob.data(), blob.size());
    return out;
}

std::vector<uint8_t> wrap_hfs0(const std::string& name, const std::vector<uint8_t>& blob) {
    size_t str_sz = (name.size() + 1 + 15) & ~size_t(15);
    std::vector<uint8_t> out(0x10 + 0x40 + str_sz + blob.size(), 0);
    std::memcpy(out.data(), "HFS0", 4);
    wr32(out.data() + 4, 1);
    wr32(out.data() + 8, uint32_t(str_sz));
    wr64(out.data() + 0x10, 0);
    wr64(out.data() + 0x18, blob.size());
    wr32(out.data() + 0x20, 0);
    std::memcpy(out.data() + 0x50, name.data(), name.size());
    std::memcpy(out.data() + 0x50 + str_sz, blob.data(), blob.size());
    return out;
}

std::vector<uint8_t> synthetic_program_nca(const uint8_t header_key[32],const uint8_t kak0[16],bool bad_name=false) {
    std::vector<uint8_t> exefs(512),nca(4096);
    std::memcpy(exefs.data(),"PFS0",4);wr32(exefs.data()+4,2);wr32(exefs.data()+8,32);
    wr64(exefs.data()+0x18,128);wr64(exefs.data()+0x28,128);wr64(exefs.data()+0x30,128);wr32(exefs.data()+0x38,5);
    std::memcpy(exefs.data()+0x40,"main\0main.npdm",15);
    std::memcpy(exefs.data()+0x60,"NSO0",4);std::memcpy(exefs.data()+0xe0,"META",4);
    std::memcpy(nca.data()+0x200,"NCA3",4);wr64(nca.data()+0x210,0x0100123456780000ull);
    wr32(nca.data()+0x240,6);wr32(nca.data()+0x244,7);wr32(nca.data()+0x250,7);wr32(nca.data()+0x254,8);
    const uint8_t body_key[16]={1};aes128_ecb_encrypt_block(kak0,body_key,nca.data()+0x320);
    nca[0x402]=1;nca[0x404]=1;wr64(nca.data()+0x448,512);
    nca[0x604]=1;std::memcpy(nca.data()+0x608,"IVFC",4);wr64(nca.data()+0x698,512);
    if(bad_name){std::memset(exefs.data()+0x40,0,32);std::memcpy(exefs.data()+0x40,"../../escape\0main.npdm",23);wr32(exefs.data()+0x38,13);}
    std::memcpy(nca.data()+0xc00,exefs.data(),512);wr64(nca.data()+0xe00,0x50);
    aes128_xts_encrypt(header_key,0,nca.data(),0xc00);return nca;
}

std::vector<uint8_t> wrap_xci(const std::string& nca_name, const std::vector<uint8_t>& nca) {
    auto secure = wrap_hfs0(nca_name, nca);
    auto root_hfs = wrap_hfs0("secure", secure);
    std::vector<uint8_t> xci(0x200 + root_hfs.size(), 0);
    std::memcpy(xci.data() + 0x100, "HEAD", 4);
    wr64(xci.data() + 0x130, 0x200);
    wr64(xci.data() + 0x138, root_hfs.size());
    std::memcpy(xci.data() + 0x200, root_hfs.data(), root_hfs.size());
    return xci;
}

void write_bytes(const fs::path& p, const uint8_t* data, size_t n) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data), std::streamsize(n));
    assert(bool(f));
}

} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    const fs::path root = fs::path(argv[1]);
    fs::create_directories(root);

    // 1) NIST FIPS-197 AES-128 test vector
    const uint8_t nist_key[16] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
    const uint8_t nist_pt[16]  = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
    const uint8_t nist_ct[16]  = {0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
    uint8_t enc[16]{}, dec[16]{};
    aes128_ecb_encrypt_block(nist_key, nist_pt, enc);
    assert(std::memcmp(enc, nist_ct, 16) == 0);
    aes128_ecb_decrypt_block(nist_key, enc, dec);
    assert(std::memcmp(dec, nist_pt, 16) == 0);

    // 2) prod.keys loading
    const uint8_t hkey[32] = {
        0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
        0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f
    };
    const uint8_t kak0[16] = {0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f};
    const fs::path keys_file = root / "switch" / "prod.keys";
    fs::create_directories(keys_file.parent_path());
    {
        std::ofstream kf(keys_file);
        kf << "# Synthetic test keys\n";
        kf << "header_key = 101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f\n";
        kf << "key_area_key_application_00 = 303132333435363738393a3b3c3d3e3f\n";
    }
    KeySet keys;
    std::string found, err;
    assert(load_default_prod_keys(root.string(), keys, found, err));
    assert(found == "/switch/prod.keys" && keys.has_header_key && keys.kak_app.count(0) == 1);

    // 3) Single NSP (Switch 1)
    auto nca = make_synthetic_control_nca(hkey, kak0, 0x0100123456780000ull, "Switch 1 Synthetic Quest", "1.2.3");
    auto nsp = wrap_pfs0("control.nca", nca);
    const fs::path nsp_path = root / "test.nsp";
    write_bytes(nsp_path, nsp.data(), nsp.size());
    Sw1Metadata m1;
    assert(read_sw1_metadata(Input(nsp_path), keys, m1, err));
    assert(m1.container == ContainerKind::Nsp && m1.platform == PlatformKind::Switch1);
    assert(m1.base_title_id == 0x0100123456780000ull && m1.title == "Switch 1 Synthetic Quest" && m1.display_version == "1.2.3");
    assert(m1.icon.size() == 128 && m1.icon[0] == 0xFF && m1.icon[1] == 0xD8);

    // 4) Split NSP folder (00, 01, 02)
    const fs::path split_dir = root / "split_game.nsp";
    size_t c1 = nsp.size() / 3, c2 = nsp.size() / 3;
    write_bytes(split_dir / "00", nsp.data(), c1);
    write_bytes(split_dir / "01", nsp.data() + c1, c2);
    write_bytes(split_dir / "02", nsp.data() + c1 + c2, nsp.size() - c1 - c2);
    Sw1Metadata m2;
    Input split_in(split_dir);
    assert(split_in.parts().size() == 3);
    assert(read_sw1_metadata(split_in, keys, m2, err));
    assert(m2.title == "Switch 1 Synthetic Quest" && m2.platform == PlatformKind::Switch1);

    // 5) Single XCI (Switch 1)
    auto xci = wrap_xci("control.nca", nca);
    const fs::path xci_path = root / "card.xci";
    write_bytes(xci_path, xci.data(), xci.size());
    Sw1Metadata m3;
    assert(read_sw1_metadata(Input(xci_path), keys, m3, err));
    assert(m3.container == ContainerKind::Xci && m3.platform == PlatformKind::Switch1 && m3.title == "Switch 1 Synthetic Quest");

    // 6) Container & platform classification
    assert(detect_container_kind("Game.NSP") == ContainerKind::Nsp);
    assert(detect_container_kind("Game.xci") == ContainerKind::Xci);
    assert(detect_container_kind("Game.nup") == ContainerKind::Nup);
    assert(classify_title_id(0x0100000000010000ull) == PlatformKind::Switch1);
    assert(classify_title_id(0x040000B0196AA000ull) == PlatformKind::Switch2);

    // 7) PartedFile: a FAT32 romfs.bin folder of parts reads back as the same stream; no empty last part; part limit
    {
        std::vector<uint8_t> data(2500);
        for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(i * 7 + 3);
        const fs::path image = root / "parted" / "romfs.bin";
        write_bytes(image, data.data(), 10);  // (an earlier single-file image there: replaced by the folder)
        PartedFile parts;
        assert(parts.open(image, 1000));
        for (size_t at = 0; at < data.size(); at += 333) assert(parts.write(data.data() + at, std::min<size_t>(333, data.size() - at)));
        assert(parts.close() && parts.parts() == 3);
        assert(fs::is_directory(image) && fs::file_size(image / "00") == 1000 && fs::file_size(image / "01") == 1000 &&
               fs::file_size(image / "02") == 500);
        Input back(image);
        assert(back.size() == data.size() && back.read(0, data.size()) == data);

        PartedFile exact;  // (a stream that fills its last part exactly opens no further, empty, part)
        assert(exact.open(image, 1250) && exact.write(data.data(), data.size()) && exact.close());
        assert(exact.parts() == 2 && !fs::exists(image / "02") && Input(image).read(0, data.size()) == data);

        PartedFile single;  // (part size 0: one file, replacing the folder, as on an exFAT card)
        assert(single.open(image, 0) && single.write(data.data(), data.size()) && single.close());
        assert(fs::is_regular_file(image) && fs::file_size(image) == data.size());

        PartedFile many;  // (kaiHEN reads at most 64 parts: a 65th is refused, not written)
        std::vector<uint8_t> ones(PartedFile::kMaxParts + 1, 1);
        assert(many.open(root / "parted" / "many", 1) && !many.write(ones.data(), ones.size()) && !many.close());
        assert(!fs::exists(root / "parted" / "many" / "64"));
    }

    // 8) Real extraction from synthetic single/split containers, with cancellation preserving the source.
    {
        const auto program=synthetic_program_nca(hkey,kak0);const auto package=wrap_pfs0("program.nca",program);
        const auto source=root/"program.nsp";write_bytes(source,package.data(),package.size());
        const auto split=root/"program-split.nsp";
        write_bytes(split/"00",package.data(),1234);write_bytes(split/"01",package.data()+1234,package.size()-1234);
        for(const auto& src:{source,split}) {
            Sw1ExtractInfo info;std::string why;const auto dest=root/(src.filename().string()+"-extracted");
            const bool ok=extract_sw1_for_layered(Input(src),keys,dest,info,{},why,nullptr,true);
            if(!ok)std::cerr<<why<<"\n";
            assert(ok&&info.title_id==0x0100123456780000ull);
            assert(fs::file_size(dest/"exefs/main")==128&&fs::file_size(dest/"exefs/main.npdm")==128);
            Input image(dest/"romfs.bin");assert(image.size()==512&&image.read(0,1)[0]==0x50);
            Sw1ExtractInfo readback;assert(read_extracted_sw1_info(dest,readback)&&readback.title_id==info.title_id);
        }
        const auto unsafe_program=synthetic_program_nca(hkey,kak0,true);const auto unsafe_package=wrap_pfs0("program.nca",unsafe_program);const auto unsafe=root/"unsafe.nsp";write_bytes(unsafe,unsafe_package.data(),unsafe_package.size());
        Sw1ExtractInfo blocked;std::string blocked_error;
        assert(!extract_sw1_for_layered(Input(unsafe),keys,root/"unsafe-output",blocked,{},blocked_error,nullptr,true));
        assert(!fs::exists(root/"escape")&&!fs::exists(root/"unsafe-output/info.txt"));
        Sw1ExtractInfo canceled;std::string why;
        bool ok=false;
        try{ok=extract_sw1_for_layered(Input(split),keys,root/"cancel-extract",canceled,
            [](const std::string&,double){throw std::runtime_error("synthetic cancel");},why,nullptr,true);}
        catch(const std::runtime_error&){/* Progress may cancel before the extractor's inner try block. */}
        assert(!ok&&!fs::exists(root/"cancel-extract/info.txt"));assert(Input(split).read(0,package.size())==package);
    }
    std::cout << "PASS: AES, synthetic keys, single/split NSP metadata+extraction, XCI, NACP, FAT32 parts, extraction cancellation\n";
    return 0;
}
