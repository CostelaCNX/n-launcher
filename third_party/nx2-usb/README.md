# Pinned USB reader

Source: [Olmectron/nx2-flow v0.7.3](https://github.com/Olmectron/nx2-flow/tree/182d33f15909b0aa979150207580927b0859b70a/menu/source/usb).

The `usb/` directory is unchanged upstream source. `config/usb.json` records its revision and SHA-256 hashes; `tools/prepare_flow.py` verifies them before building. Updates require manual review. This addition does not replace the pinned game runtime.

Transport code is GPL-2.0-or-later, under the existing menu license at `third_party/nx2-flow/menu/LICENSE`. FatFs carries its own notice in `usb/fatfs/LICENSE.txt`. Both licenses are included by the release packager.
