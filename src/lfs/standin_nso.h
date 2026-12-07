// The service stand-in module (third_party/kaihen-standin, built by tools/build_standin.py and embedded by
// tools/build_gui.py between nl_standin_begin and nl_standin_end), written to the card where the LayeredFS backend takes
// it from (standin_in, lfs_core.h) whenever the card's copy differs.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif
extern const uint8_t nl_standin_begin[];
extern const uint8_t nl_standin_end[];
#ifdef __cplusplus
}
#endif

static inline void lfs_ensure_standin_nso(void) {
    const char *path = "sdmc:/nx2-flow/standin.nso";
    const size_t size = (size_t)(nl_standin_end - nl_standin_begin);
    struct stat st;
    if (stat(path, &st) == 0 && (size_t)st.st_size == size) {
        FILE *chk = fopen(path, "rb");
        if (chk) {
            static uint8_t cur[0x10000];
            const size_t n = size <= sizeof cur ? fread(cur, 1, size, chk) : 0;
            fclose(chk);
            if (n == size && memcmp(cur, nl_standin_begin, size) == 0) return;
        }
    }
    mkdir("sdmc:/nx2-flow", 0777);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(nl_standin_begin, 1, size, f);
    fclose(f);
}
