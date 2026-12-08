// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "sw1_container.hpp"
#include <functional>

namespace nx2link {
struct UsbEntry { std::string name; bool directory; uint64_t size; };
// The transport exposes no write, rename or removal operation.
struct UsbReader {
    virtual ~UsbReader() = default;
    virtual std::vector<UsbEntry> list(const std::string&) = 0;
    virtual void read(const std::string&, uint64_t, void*, size_t) = 0;
};
struct UsbGame { std::string path; Sw1ExtractInfo info; uint64_t size{}; };
using UsbCancel = std::function<bool()>;
bool valid_usb_path(const std::string& path);
std::vector<UsbGame> scan_usb(UsbReader&, const std::filesystem::path& scratch, const UsbCancel&);
// Fresh code is copied in bounded chunks, then published by rename. Saves are outside this directory.
Sw1ExtractInfo stage_usb(UsbReader&, const std::string& path, const std::filesystem::path& home, const UsbCancel&);
}
