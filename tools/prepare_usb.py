#!/usr/bin/env python3
"""Generate the menu-only writable adaptation; preserve the reviewed upstream snapshot."""
from pathlib import Path
import hashlib, json, shutil
ROOT=Path(__file__).resolve().parents[1]

def prepare():
    source=ROOT/'third_party/nx2-usb'
    pin=json.loads((ROOT/'config/usb.json').read_text(encoding='utf-8'))
    out=ROOT/'build/usb'
    for name, expected in pin['files'].items():
        data=(source/name).read_bytes()
        if hashlib.sha256(data).hexdigest()!=expected:
            raise RuntimeError(f'Pinned USB source changed: {name}')
        target=out/name;target.parent.mkdir(parents=True,exist_ok=True);target.write_bytes(data)
    p=out/'usb/ffconf.h';s=p.read_text(encoding='utf-8')
    s=s.replace('#define FF_FS_READONLY\t1','#define FF_FS_READONLY\t0')
    s=s.replace('#define FF_USE_MKFS\t\t0', '#ifdef USB_TEST_MKFS\n#define FF_USE_MKFS 1\n#else\n#define FF_USE_MKFS 0\n#endif')
    p.write_text('/* GENERATED menu adaptation: writes gated by the explicit extraction session. No formatting in production. */\n'+s,encoding='utf-8')
    p=out/'usb/usbms.c';s=p.read_text(encoding='utf-8')
    def patch(before,after):
        nonlocal s
        if s.count(before)!=1:raise RuntimeError('USB patch mismatch: '+before[:70])
        s=s.replace(before,after)
    patch('static bool g_ready, g_mounted;', 'static bool g_ready, g_mounted;\nstatic bool g_writable, g_write_failed;\nstatic u64 g_volume_blocks;\nstatic int write_blocks(u32 lba, u32 count, const u8* data);\nstatic int sync_drive(void);')
    patch('pdrv == 0 && g_ready ? STA_PROTECT : STA_NOINIT','pdrv == 0 && g_ready ? (g_writable ? 0 : STA_PROTECT) : STA_NOINIT')
    patch('    (void)pdrv, (void)buff, (void)sector, (void)count;\n    return RES_WRPRT;', '''    if (!g_writable) return RES_WRPRT;
    if (pdrv || !g_ready || g_write_failed) return RES_NOTRDY;
    const u64 lba = (u64)sector + g_info.partition_lba;
    if (!count || !g_volume_blocks || sector >= g_volume_blocks || count > g_volume_blocks - sector ||
        lba >= g_info.block_count || count > g_info.block_count - lba) return RES_PARERR;
    if (write_blocks((u32)lba, count, buff)) { g_write_failed = true; return RES_ERROR; }
    return RES_OK;''')
    patch('case CTRL_SYNC: return RES_OK;', 'case CTRL_SYNC: return g_writable ? (sync_drive() ? RES_ERROR : RES_OK) : RES_OK;')
    patch('*(LBA_t*)buff = g_info.block_count - g_info.partition_lba;', '*(LBA_t*)buff = (LBA_t)g_volume_blocks;')
    patch('    if (lba + count > g_info.block_count) return RES_PARERR;', '    if (lba + count > g_info.block_count || !g_volume_blocks || sector >= g_volume_blocks || count > g_volume_blocks - sector) return RES_PARERR;')
    patch('    u8* b = malloc(bs * 2', '    g_volume_blocks = 0;\n    u8* b = malloc(bs * 2')
    patch('        *lba = 0, rc = 0;', '        g_volume_blocks = g_info.block_count;\n        *lba = 0, rc = 0;')
    patch('                if (first > 0xffffffffu) goto out;', '                const u64 last = rd64le(g + 40);\n                if (!first || first > 0xffffffffu || last < first || last >= g_info.block_count) goto out;\n                g_volume_blocks = last - first + 1;')
    patch('            *lba = start, rc = 0;', '            const u32 blocks = rd32le(e + 12);\n            if (!blocks || (u64)start + blocks > g_info.block_count) goto out;\n            g_volume_blocks = blocks;\n            *lba = start, rc = 0;')
    patch('    g_mounted = false, g_ready = false;', '    g_mounted = false, g_ready = false;\n    g_writable = false;')
    # Implementation shares the transport lock and mounted FatFs instance. No runtime or HEN changes.
    s+='\n#include "usb_write_impl.h"\n'
    p.write_text(s,encoding='utf-8')
    return out

if __name__=='__main__':print(prepare())
