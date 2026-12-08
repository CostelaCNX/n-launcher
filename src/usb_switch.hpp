// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nx2link/usb_library.hpp"
#include "library.h"
namespace nlauncher {
std::vector<Flow::Game> scan_usb_games(const nx2link::UsbCancel&);
nx2link::Sw1ExtractInfo prepare_usb_game(const std::string&, const std::string&, const nx2link::UsbCancel&);
std::string extract_usb_game(const std::string& source, const std::string& title_id,
                            const std::string& update, const nx2link::Sw1Progress& progress,
                            const nx2link::UsbCancel& cancel);
}
