# USB game folders (experimental)

Choose **L → Origem dos jogos / Games from → USB**. **X** rescans after connecting or changing a drive; select **SD** in the same setting to return to the normal library. This build scans on request, without automatic hotplug refresh or a speed benchmark.

The drive must be FAT32 or exFAT and expose USB mass storage with SCSI bulk-only transport. The reviewed reader supports whole disks, MBR and GPT and selects one volume. Its READ CAPACITY(10) addressing is limited to at most 2 TiB. Compatibility and performance depend on the drive, adapter and USB link.

## Requirements

An active kaiHEN session with LayeredFS and **both files from the nx2 USB fork**, matched to the installed kaiHEN version: `kaihen/bin/hen/main` and `kaihen/bin/ro/main`. See the [upstream USB guide](https://github.com/Olmectron/nx2-flow/blob/182d33f15909b0aa979150207580927b0859b70a/docs/wiki/Games-from-a-USB-drive.md) and its matching release packages. Preserve the original files when installing that fork yourself. Its changes take effect after restarting and activating kaiHEN again. N Launcher does not install it or restart the console.

The compatibility check inspects files on the SD; it cannot prove they match the currently running session. A changed or incomplete installation must be resolved before testing. Existing SD loading remains available.

### CivSwitchFS v6 entrypoint

CivSwitchFS v6 is distinct from SeanHeuc's Civ-Autoloader. For the v6 package based on official kaiHEN 20261201.1, use the **official-base** USB fork. Its `hen/main` and `ro/main` have different sizes, so the SD's `kaihen/kaihen-civswitch.json` must declare their actual sizes (276772 and 44373 bytes respectively for the reviewed fork). Preserve every other entry and leave identity checks enabled. The v6 source reads this descriptor from SD at startup; changing these two binaries does not require reinstalling the exploit save. Preserve the existing bootstrap, payload, game, attach and shared libraries.

Before updating an existing v6 installation, back up `kaihen/bin/hen/main`, `kaihen/bin/ro/main` and `kaihen/kaihen-civswitch.json`. Apply both official-base fork binaries and update only their size entries in the descriptor. If the Autoloader pair was previously copied, replace both with the official-base pair. Restart the console and activate the existing v6 chain again. Hardware validation of this combination remains pending; restore all three backups if the chain cannot start.

Use extracted folders produced by N Launcher or a compatible nx2-flow extraction:

```text
games/Example/
  info.txt
  exefs/
    main
    main.npdm
    ...
  romfs.bin
```

Alternatively, `romfs.bin` can be a directory containing nonempty parts `00`, `01`, … without gaps, with at most 64 parts. Folders are searched up to four levels below the drive root. `info.txt` must identify the title and platform. Folders without these required files are unsupported. A malformed candidate reports an error; correct it and press X. NUP/NSP/XCI/NSZ containers on USB are **not supported by this path**; the existing SD container reader is unchanged.

## Extract directly from SD to USB

In the SD library, select a source container and open **Y → Options → Extract / Prepare → USB**, then confirm **Write this game to USB** with a fresh A press. Sources may be single or split NUP, NSP, XCI or NSZ; encrypted SW1 containers retain the existing prod.keys requirements. For native NUPs, SD preparation keeps the direct loader behavior; USB extraction produces a LayeredFS layout without changing the saved launch mode.

The menu writes directly to a new hidden staging directory on the drive, then renames it to `/n-launcher/<title_id>/` after extraction, readback of the RomFS header, file closure and cache synchronization. An existing destination is refused; move or remove it on a computer before extracting another version. FAT32 uses `romfs.bin/00`, `01`, … for large images; exFAT uses one file. There is no whole-game intermediate copy on SD. NSZ/update conversion can require additional temporary space on USB.

**Do not unplug the drive during extraction.** B requests cancellation at the next progress boundary. Canceled/failed output stays unpublished and may leave a hidden `.extract-...` directory; it can be removed from the USB drive on a computer after the app has exited. Source files and saves are preserved. After success, choose **L → Games from → USB** and press X to rescan. Direct launching of NUP/NSP/XCI/NSZ containers from USB is still unsupported.

The extraction session alone enables SCSI writes. The normal library/launch session still rejects `disk_write`. The writable mount is restricted to its new staging subtree; no formatting function is included in the production build. Writes are bounded to the selected volume, and transfer, full/protected-media or synchronization failures prevent a successful publication report. The first implementation uses conservative 4 KiB write transfers. Neither write performance nor safe recovery after power loss has been confirmed on console; FAT32/exFAT are not transactional filesystems.

USB extraction uses the menu's USB driver and needs no additional kaiHEN replacement. Playing the output still requires the USB fork already described above.

## Starting and restoring

The menu copies fresh ExeFS and metadata in 64 KiB chunks to `<title_id>/usb-game/` under the application's SD folder. It does not copy the RomFS. A partial copy cannot replace existing prepared code; a previous interrupted rename is recovered. ExeFS is limited to 128 flat files, 512 MiB per file and 1 GiB total.

The drive is released before launch. LayeredFS writes `nx2.ini` with `image = usb:/.../romfs.bin`, `replace = 1` and the conservative 4096-byte × 4 transfer configuration. Failure to create that configuration blocks launch and triggers restoration; it never falls back to launching without the USB image. The fork reacquires the drive and reads RomFS while the game runs.

**Keep the drive connected for the entire game.** Loss of the drive can stop the game and lose unsaved progress. Slow USB links can produce long loading times or stalls, especially for Switch 2 titles. No USB performance or title compatibility has been confirmed for this N Launcher implementation yet.

Normal USB browsing is read-only; the explicit extraction operation above can write a new game folder. Settings, logs, launch preparation and saves remain on SD; existing per-title donor/save settings are reused. USB options currently expose donor selection only. The established LayeredFS rule still applies: **reopen N Launcher after closing a game so donor files and saves can be restored before starting the donor directly**. Neither audio nor saving over this USB route has been validated on a console.

## Source and validation

USB transport: nx2-flow **v0.7.3**, revision `182d33f15909b0aa979150207580927b0859b70a`; text hashes with LF line endings in `config/usb.json`, checked by the build. The original source content is retained; `tools/prepare_usb.py` generates the reviewed menu-only write adaptation in the build directory. The existing runtime pin is unchanged. GPL notices and the FatFs license are retained; the release packager includes the FatFs license.

Synthetic host tests cover listing, single/split RomFS, bounded code copying, cancellation, removal, unsafe paths, publication and recovery. A real FatFs instance on synthetic FAT32/exFAT media exercises the generated WRITE(10) driver, MBR/GPT bounds, write gating, no-overwrite publication and full/protected/failed-write/bad-status/synchronization cases; synthetic single/split NSPs exercise extraction and cancellation. They do not emulate `usb:hs`, the USB controller, or the fork serving a running game. NRO/link-map checks establish binary format and SDK linkage only. Console validation is pending.
