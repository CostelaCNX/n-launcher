// From nx2-layered (MIT; layered/lfs_donor.h of its development, 64fe62e), shared with it unchanged: changes made here go there
// too, and back. (cfg_read and cfg_write are nx2-layered's own: nx2-flow keeps a game's choice in its game.cfg.)
//
// Which titles a direct program's game can run in place of (its "donor"), and what Donor options chose for it. Shared by the
// direct programs (launcher.c) and Donor options (options.c). After lfs_core.h; ns is opened around all of this by the program.
//
// A game's kind, given at its build (tools/layered.py), and the rule of the donors it takes:
//   1 a game for the earlier console, run in the compatibility mode: only a title of the same kind (a 01 id with no 04 beside it);
//   2 a native game (a 04 id): only a native title;
//   3 an enhanced edition (a 01 id that runs as 04): an enhanced edition, or a native title as the fallback;
//   4 a 32-bit game for the earlier console (its main.npdm's 64-bit flag clear): only a 32-bit title of the same kind, with the
//     same address space. The process is made from the title's main.npdm, which can't be replaced: a 64-bit title makes a 64-bit
//     process, where a 32-bit game's code can't run. A 64-bit game (kind 1) is never run in place of a 32-bit title, either.
//
// Each game's choice is /nx2/<game>/donor.cfg, lines of key=value (a missing file or key: the default):
//   mode=auto     the title the homebrew menu was started over when it fits, else another that fits, the game itself last
//   mode=current  only the title the homebrew menu was started over
//   mode=random   any title that fits and can start now
//   mode=title    the one title in title=<16 hex digits>
//   self=1        the game may run in place of its own installed copy (0: never)
//   slot=1        which of nine saves on the card the game uses (1 to 9: save-lfs, save-lfs-2 ... save-lfs-9; lfs_core.h)
//   ask=1         the direct program shows its settings before it starts the game (0: it starts it at once; B held shows them)
// /nx2/<game>/direct.txt says which game the folder's direct program is: "<title id> <kind> <name>" (written by
// tools/layered.py install and by the program each time it starts), for Donor options to list it.
#pragma once
#pragma GCC diagnostic ignored "-Wunused-function"  // (each program uses some of these)

enum { MODE_AUTO, MODE_CURRENT, MODE_RANDOM, MODE_TITLE };
typedef struct {
    int mode, self, slot, ask;
    u64 title;
} DonorCfg;

static void cfg_read(const char *game, DonorCfg *c) {
    c->mode = MODE_AUTO, c->self = 1, c->title = 0, c->slot = 1, c->ask = 1;
    char p[256], line[128];
    snprintf(p, sizeof p, "sdmc:/nx2/%s/donor.cfg", game);
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        v[strcspn(v, "\r\n ")] = 0;
        if (!strcmp(line, "mode"))
            c->mode = !strcmp(v, "current") ? MODE_CURRENT : !strcmp(v, "random") ? MODE_RANDOM : !strcmp(v, "title") ? MODE_TITLE : MODE_AUTO;
        else if (!strcmp(line, "self")) c->self = atoi(v) != 0;
        else if (!strcmp(line, "title")) c->title = strtoull(v, NULL, 16);
        else if (!strcmp(line, "slot")) c->slot = atoi(v);
        else if (!strcmp(line, "ask")) c->ask = atoi(v) != 0;
    }
    fclose(f);
    if (c->mode == MODE_TITLE && !c->title) c->mode = MODE_AUTO;
    if (c->slot < 1 || c->slot > 9) c->slot = 1;
}
static int cfg_write(const char *game, const DonorCfg *c) {
    static const char *const modes[] = {"auto", "current", "random", "title"};
    char p[256];
    snprintf(p, sizeof p, "sdmc:/nx2/%s/donor.cfg", game);
    FILE *f = fopen(p, "w");
    if (!f) return -1;
    fprintf(f, "mode=%s\nself=%d\nslot=%d\nask=%d\n", modes[c->mode], c->self, c->slot, c->ask);
    if (c->title) fprintf(f, "title=%016llx\n", (unsigned long long)c->title);
    return fclose(f) ? -1 : 0;
}

// the console's titles (with any game card's it knows)
static u64 lfs_ids[512];
static int lfs_n;
static int titles_read(void) {
    lfs_n = 0;
    NsApplicationRecord rec[64];
    for (s32 offset = 0; lfs_n < 512;) {
        s32 got = 0;
        if (R_FAILED(nsListApplicationRecord(rec, 64, offset, &got)) || got <= 0) break;
        for (s32 k = 0; k < got && lfs_n < 512; k++) lfs_ids[lfs_n++] = rec[k].application_id;
        offset += got;
    }
    return lfs_n;
}

// Where a title's game is: on the console (built-in memory or the SD card), on a game card, or neither (a game card's title stays
// in the console's list after its card is taken out, and an archived title stays there too). Each is a content meta status.
// (Asked first only "is it a game card's?": with its card out, a card's title answered no, was taken as installed, and the
// system was asked to start a game that wasn't there, which closed the title under the homebrew menu; 2026-11-28.)
static int lfs_where(u64 id, int *storages) {  // (1 installed, 2 on a game card, 0 neither; storages: what the status said)
    NsApplicationContentMetaStatus st[16];
    s32 n = 0;
    int got = 0;
    *storages = 0;
    if (R_FAILED(nsListApplicationContentMetaStatus(id, 0, st, 16, &n))) return 0;
    for (s32 k = 0; k < n; k++) {
        if (st[k].meta_type != NcmContentMetaType_Application) continue;
        *storages = *storages * 16 + (st[k].storageID & 15);
        if (st[k].storageID == NcmStorageId_BuiltInUser || st[k].storageID == NcmStorageId_SdCard) got = 1;
        else if (st[k].storageID == NcmStorageId_GameCard && !got) got = 2;
    }
    return got;
}
static int on_card(u64 id) {
    int s;
    return lfs_where(id, &s) == 2;
}
// can start now: installed on the console, or on a game card whose card is in: its control data read from the content itself
// (StorageOnly), which can't be done without the card. Asked once per title.
static u64 asked_ids[64];
static int asked_ok[64], asked_n;
static u64 lfs_host;  // (the title the program runs over, set by the direct program: it is running, so it is there)
static int usable(u64 id) {
    for (int k = 0; k < asked_n; k++)
        if (asked_ids[k] == id) return asked_ok[k];
    int storages = 0, ok;
    const char *said;
    const int where = lfs_where(id, &storages);
    if (lfs_host && ((lfs_host ^ id) & 0x00FFFFFFFFFFF000ull) == 0) {
        ok = 1, said = "the title this was opened over: running now, so it is here";
    } else if (where == 1) {
        ok = 1, said = "installed";
    } else {
        // on a game card, or a title the status says nothing of (a Switch 2 game card's said nothing: storage 0, while it was in and
        // running; 2026-11-28): its content read, which can be done only while it is there
        ok = control_of(id, NsApplicationControlSource_StorageOnly);
        said = where == 2 ? (ok ? "on its game card, which is in" : "on its game card, which isn't in")
                          : (ok ? "its content can be read: it is here" : "can't start now: its game card isn't in, or it isn't downloaded");
    }
    if (asked_n < 64) asked_ids[asked_n] = id, asked_ok[asked_n++] = ok;
    say("  %016llx: %s (storage %x)\n", (unsigned long long)id, said, storages);
    return ok;
}

// What the console said of a title that was taken as not here, written to a file for a report (a game that is there taken as not
// here: a false positive, to be told apart from the rest by what is in this file).
static void card_check(u64 id, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    const u32 v = hosversionGet();
    fprintf(f, "Why a title was taken as not here (nx2-layered)\n\nthe title: %016llx\nthe title the program ran over: %016llx\n"
            "system version: %u.%u.%u\n\n", (unsigned long long)id, (unsigned long long)lfs_host, HOSVER_MAJOR(v), HOSVER_MINOR(v),
            HOSVER_MICRO(v));
    NsApplicationContentMetaStatus st[16];
    s32 n = 0;
    const Result rc = nsListApplicationContentMetaStatus(id, 0, st, 16, &n);
    fprintf(f, "content meta status: result %x, %d entr%s (storage: 1 host, 2 game card, 3 built-in system, 4 built-in user, "
            "5 SD card, 6 any)\n", rc, (int)n, n == 1 ? "y" : "ies");
    for (s32 k = 0; k < n && k < 16; k++)
        fprintf(f, "  %d: type %u, storage %u, version %u\n", (int)k, st[k].meta_type, st[k].storageID, st[k].version);
    for (int src = 0; src < 3; src++) {
        static const NsApplicationControlSource srcs[3] = {NsApplicationControlSource_CacheOnly, NsApplicationControlSource_Storage,
                                                            NsApplicationControlSource_StorageOnly};
        static const char *const names[3] = {"cached", "storage", "storage only (needs the game there)"};
        fprintf(f, "control data, %s: %s\n", names[src], control_of(id, srcs[src]) ? "read" : "NOT read");
    }
    NsApplicationRecord rec[64];
    s32 got = 0;
    if (R_SUCCEEDED(nsListApplicationRecord(rec, 64, 0, &got)))
        for (s32 k = 0; k < got; k++)
            if (rec[k].application_id == id) fprintf(f, "its record: last event %u, attributes %u\n", rec[k].last_event, rec[k].attributes);
    fclose(f);
}

static u64 base01(u64 id) { return (id & 0x00FFFFFFFFFFFFFFull) | 0x0100000000000000ull; }
static u64 base04(u64 id) { return (id & 0x00FFFFFFFFFFFFFFull) | 0x0400000000000000ull; }
static int has(u64 id) {
    for (int k = 0; k < lfs_n; k++)
        if (folder_of(lfs_ids[k]) == folder_of(id)) return 1;
    return 0;
}
// The program id a title runs with, which names its kaiHEN folder: an enhanced edition (a 01 id with its 04 beside it) runs as 04.
static u64 run_id(u64 id) { return (id >> 56) == 0x01 && has(base04(id)) ? base04(id) : id; }
static int is_compat(u64 d) { return (d >> 56) == 0x01 && !has(base04(d)); }
static int is_edition(u64 d) { return ((d >> 56) == 0x01 && has(base04(d))) || ((d >> 56) == 0x04 && has(base01(d))); }
// An installed title's main program's main.npdm flags (its byte 0x0C: bit 0 64-bit, bits 1-3 the address space), -1 if they
// can't be read. ns doesn't say whether a title is 32-bit: its program's ExeFS is opened (ncm: where its program content is;
// fs: that content's code, type 0), as a homebrew may under kaiHEN (full access to fs). Read once per title.
static u64 npdm_ids[128];
static int npdm_val[128], npdm_n;
static int npdm_flags(u64 id) {
    for (int k = 0; k < npdm_n; k++)
        if (npdm_ids[k] == id) return npdm_val[k];
    int out = -1;
    static const NcmStorageId storages[3] = {NcmStorageId_SdCard, NcmStorageId_BuiltInUser, NcmStorageId_GameCard};
    if (R_SUCCEEDED(ncmInitialize())) {
        for (int k = 0; k < 3 && out < 0; k++) {
            NcmContentMetaDatabase db;
            if (R_FAILED(ncmOpenContentMetaDatabase(&db, storages[k]))) continue;
            NcmContentMetaKey key;
            NcmContentId cid;
            if (R_SUCCEEDED(ncmContentMetaDatabaseGetLatestContentMetaKey(&db, &key, id)) &&
                R_SUCCEEDED(ncmContentMetaDatabaseGetContentIdByType(&db, &cid, &key, NcmContentType_Program))) {
                NcmContentStorage cs;
                if (R_SUCCEEDED(ncmOpenContentStorage(&cs, storages[k]))) {
                    char path[FS_MAX_PATH] = {0};
                    FsFileSystem fs;
                    if (R_SUCCEEDED(ncmContentStorageGetPath(&cs, path, sizeof path, &cid)) &&
                        R_SUCCEEDED(fsOpenFileSystemWithId(&fs, id, (FsFileSystemType)0, path, FsContentAttributes_All))) {  // (0: Code)
                        FsFile f;
                        if (R_SUCCEEDED(fsFsOpenFile(&fs, "/main.npdm", FsOpenMode_Read, &f))) {
                            u8 h[0x10] = {0};
                            u64 got = 0;
                            if (R_SUCCEEDED(fsFileRead(&f, 0, h, sizeof h, FsReadOption_None, &got)) && got == sizeof h && !memcmp(h, "META", 4))
                                out = h[0x0C];
                            fsFileClose(&f);
                        }
                        fsFsClose(&fs);
                    }
                    ncmContentStorageClose(&cs);
                }
            }
            ncmContentMetaDatabaseClose(&db);
        }
        ncmExit();
    }
    if (npdm_n < 128) npdm_ids[npdm_n] = id, npdm_val[npdm_n++] = out;
    say("  %016llx: main.npdm %s\n", (unsigned long long)id, out < 0 ? "can't be read" : (out & 1) ? "64-bit" : "32-bit");
    return out;
}
static int is_32bit(u64 d) {  // (known to be: a title whose main.npdm can't be read is taken as 64-bit, as most are)
    const int f = npdm_flags(d);
    return f >= 0 && !(f & 1);
}
static int lfs_aspace = -1;  // (a 32-bit game's address space, bits 1-3 of its main.npdm's flags: set by the program; -1 not known)
// Under kaiHEN, a homebrew can't open an installed title's code (fs refuses type 0 and 7, and fsp-ldr isn't given; 2026-11-28),
// so whether a title is 32-bit can't be read on the console. A 32-bit game (kind 4) then runs in place of: itself (lfs_self, its
// own title: it is 32-bit); a title known to be 32-bit; or, chosen by hand (lfs_by_hand: Donor options' "one title", or the
// title it is opened over), a title of the earlier console whose kind can't be read, after a warning.
static u64 lfs_self;
static int lfs_by_hand;
static int bits_unknown(u64 d) { return npdm_flags(d) < 0; }

static int is_native(u64 d) { return (d >> 56) == 0x04 && !has(base01(d)); }  // (a native game: not an enhanced edition's 04)
// The kind of title a donor of a game of this kind is. An enhanced edition's game takes an enhanced edition first and a native
// title second: `prefer` is 1 on the first pass, 0 on the second (on which either is taken).
static int of_kind(int kind, u64 d, int prefer) {
    if (kind == 1) return is_compat(d) && !is_32bit(d);
    if (kind == 4)
        return is_compat(d) && ((lfs_self && ((lfs_self ^ d) & ~0xFFFull) == 0) || (is_32bit(d) && (lfs_aspace < 0 || ((npdm_flags(d) >> 1) & 7) == lfs_aspace)) ||
                                (lfs_by_hand && bits_unknown(d)));
    if (kind == 2) return is_native(d);
    if (kind == 3) return prefer ? is_edition(d) : (is_native(d) || is_edition(d));
    return 0;
}
// a title's own kind, as the options show it
static const char *kind_of_title(u64 d) {
    return is_edition(d) ? "enhanced edition" : is_native(d) ? "native" : !is_compat(d) ? "?" : is_32bit(d) ? "compatibility mode, 32-bit" : "compatibility mode";
}
static const char *kind_name(int kind) {
    return kind == 1 ? "a compatibility-mode game" : kind == 2 ? "a native game" : kind == 3 ? "an enhanced edition"
           : kind == 4 ? "a 32-bit compatibility-mode game" : "a game";
}
static const char *kind_rule(int kind) {
    return kind == 1   ? "Runs in place of a 64-bit compatibility-mode title only."
           : kind == 2 ? "Runs in place of a native title only."
           : kind == 4 ? "Runs in place of a 32-bit compatibility-mode title only (the same address space)."
                       : "Runs in place of an enhanced edition, or of a native title when there is none.";
}
// Titles never used as a donor, whatever is chosen (automatic, at random, or by hand): kept out at the user's request. Its 01
// and 04 ids alike. Includes SmileBASIC 4 (full/demo) and Seedsow Lullaby (demo/full) so exploit entrypoints and their saves are never touched!
static const u64 never_donors[] = {
    0x0100c3601518c000ull, // Civilization VII
    0x0100c9100b06a000ull, // SmileBASIC 4
    0x0100b4b00f9f6000ull, // SmileBASIC 4 (Demo)
    0x010042d022aea000ull, // Seedsow Lullaby Demo
    0x010042d022ae8000ull, // Seedsow Lullaby
    0x0100f43008c44000ull, // Pokemon Legends: Z-A (Switch 2 Edition uses distinct 0400ca40208c8000 program id)
    0x010015f008c54000ull, // Pokemon HOME (cloud-only utility app, not a usable game donor)
};
static int never_donor(u64 d) {
    for (size_t k = 0; k < sizeof never_donors / sizeof *never_donors; k++)
        if ((never_donors[k] & 0x00FFFFFFFFFFF000ull) == (d & 0x00FFFFFFFFFFF000ull)) return 1;
    return 0;
}
// One title per game in the list: an enhanced edition is listed by its 01 record, not by its 04 beside it as well. Never one of
// never_donors.
static int listed(u64 d) { return !((d >> 56) == 0x04 && has(base01(d))) && !never_donor(d); }

// The size of a user's save, and of its journal, that a title's control data asks for (the system makes the save so): 0 if it
// can't be read. A game run in a title's place saves into that title's save, and can't make it larger.
static int nacp_save_sizes(u64 id, u64 *size, u64 *journal) {
    *size = *journal = 0;
    if (!control_of(id, NsApplicationControlSource_CacheOnly) && !control_of(id, NsApplicationControlSource_Storage)) return 0;
    *size = ctl->nacp.user_account_save_data_size, *journal = ctl->nacp.user_account_save_data_journal_size;
    return 1;
}
// A title's save as it is now: the smallest of its users' (read from each save's own data: one may have been enlarged); a title
// with no save yet, as its control data asks (the system makes a new one so).
static int save_sizes(u64 id, u64 *size, u64 *journal) {
    static FsSaveDataInfo users[16];
    const int n = donor_saves(id, users, 16);
    u64 s = ~0ull, j = ~0ull;
    int got = 0;
    for (int k = 0; k < n; k++) {
        FsSaveDataExtraData x;
        memset(&x, 0, sizeof x);
        if (R_FAILED(fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&x, sizeof x, FsSaveDataSpaceId_User, users[k].save_data_id)) || !x.data_size)
            continue;
        if ((u64)x.data_size < s) s = (u64)x.data_size;
        if ((u64)x.journal_size < j) j = (u64)x.journal_size;
        got = 1;
    }
    if (got) {
        *size = s, *journal = j;
        return 1;
    }
    return nacp_save_sizes(id, size, journal);
}
// whether a title's save is as large as a game asks (need, jneed: 0 0 when the game's isn't known: then it is taken as large
// enough). Asked once per title (fits_forget after a save is enlarged).
static u64 fit_ids[64];
static int fit_ok[64], fit_n;
static void fits_forget(void) { fit_n = 0; }
static int save_fits(u64 id, u64 need, u64 jneed) {
    if (!need && !jneed) return 1;
    for (int k = 0; k < fit_n; k++)
        if (fit_ids[k] == id) return fit_ok[k];
    u64 s, j;
    const int ok = !save_sizes(id, &s, &j) || (s >= need && j >= jneed);
    if (fit_n < 64) fit_ids[fit_n] = id, fit_ok[fit_n++] = ok;
    return ok;
}
