// SPDX-License-Identifier: GPL-2.0-or-later

// A game started in place of a title installed on the console, through kaiHEN's LayeredFS (lfs_run.h). The steps and their
// care are nx2-layered's (its layered/launcher.c, MIT), with the game's folders given when it starts:
//   1. what an earlier start moved is put back (nx2-flow's state, sdmc:/nx2-flow/.layered, and nx2-layered's, sdmc:/nx2/.layered);
//   2. the title to run in place of, the "donor", is picked as the game's settings say;
//   3. the game's code and files, and its mods, are moved into sdmc:/kaihen/contents/<donor's folder>/ (renamed on the card,
//      nothing copied), setting aside a folder of mods the donor had there;
//   4. the donor's saves are copied to the card the first time (sdmc:/nx2/.donor-saves/, shared with nx2-layered), and the
//      game's own saves from the card put in their place;
//   5. the system is asked to start the donor: kaiHEN serves the game's code and files in its place.
// What it did is in <nx2-flow's folder of the game>/layered-log.txt; what putting back did, in sdmc:/nx2-flow/layered-restore.txt.
#include "lfs_core.h"
#include "lfs_donor.h"
#include "lfs_run.h"

#include <strings.h>

#ifndef FLOW_STATE  // (lfs_core.h has it: nx2-layered refuses to start while it is there)
#define FLOW_STATE "sdmc:/nx2-flow/.layered"
#endif
#define SAVES_ROOT ROOT                                    // (.donor-saves/: nx2-layered's, so a donor's are copied once for both)
#define PATCHES "sdmc:/kaihen/exefs_patches/nx2-flow"      // (a game's exefs_patches/ while it runs: kaiHEN reads them there)

// ---------------------------------------------------------------- what kaiHEN says of its LayeredFS
// (kaiHEN's libkaihen/include/kaihen.h: the homebrew loader passes RO's session; RO gives a session of HEN's)
enum { RO_GET_HOMEBREW_SESSION = 65004, HEN_GET_STATUS = 0, HEN_GET_LAYEREDFS_STATUS = 24, PROTOCOL_LAYEREDFS = 13 };
enum { PHASE_READY = 10, PHASE_FAILED = 11, PHASE_UNSAFE = 12, PHASE_DISABLED = 13 };

void lfs_support(LfsSupport *o) {
    memset(o, 0, sizeof *o);
    o->phase = -1;
    const Handle ro_handle = smGetServiceOverride(smEncodeName("ldr:ro"));
    if (ro_handle == INVALID_HANDLE) {
        snprintf(o->why, sizeof o->why, "This wasn't started by kaiHEN's homebrew loader, so kaiHEN can't be asked of LayeredFS.");
        return;
    }
    Service ro;
    serviceCreate(&ro, ro_handle);
    ro.own_handle = 0;  // (the loader's: not closed here)
    Handle hen_handle = INVALID_HANDLE;
    const u64 pid = 0;
    Result rc = serviceDispatchIn(&ro, RO_GET_HOMEBREW_SESSION, pid, .in_send_pid = true,
                                  .out_handle_attrs = {SfOutHandleAttr_HipcCopy}, .out_handles = &hen_handle);
    if (R_FAILED(rc)) {
        snprintf(o->why, sizeof o->why, "kaiHEN didn't answer (%x): games start with the game loader.", rc);
        return;
    }
    Service hen;
    serviceCreate(&hen, hen_handle);
    struct {
        u64 process_id;
        u32 protocol_version;
        Result initialization_result;
    } status = {0};
    rc = serviceDispatchOut(&hen, HEN_GET_STATUS, status);
    if (R_FAILED(rc)) {
        snprintf(o->why, sizeof o->why, "kaiHEN didn't say what it is (%x): games start with the game loader.", rc);
        serviceClose(&hen);
        return;
    }
    o->answered = 1;
    o->protocol = (int)status.protocol_version;
    if (o->protocol < PROTOCOL_LAYEREDFS) {
        snprintf(o->why, sizeof o->why, "This kaiHEN is older than 20261128.1 (its protocol is %d), which has no LayeredFS. Games start "
                 "with the game loader; update kaiHEN to start them through LayeredFS.", o->protocol);
        serviceClose(&hen);
        return;
    }
    struct {
        u32 phase;
        Result result;
        u64 detail;
    } lfs = {0};
    rc = serviceDispatchOut(&hen, HEN_GET_LAYEREDFS_STATUS, lfs);
    serviceClose(&hen);
    if (R_FAILED(rc)) {
        snprintf(o->why, sizeof o->why, "kaiHEN didn't say how its LayeredFS is (%x): games start with the game loader.", rc);
        return;
    }
    o->phase = (int)lfs.phase;
    if (o->phase == PHASE_READY) {
        o->usable = 1;
    } else if (o->phase == PHASE_DISABLED) {
        snprintf(o->why, sizeof o->why, lfs.detail == 1 ? "kaiHEN's LayeredFS is turned off (sdmc:/kaihen/layeredfs/disabled is there): games "
                 "start with the game loader." : "kaiHEN turned its LayeredFS off for now (reason %llu): games start with the game loader. "
                 "Restarting kaiHEN may bring it back.", (unsigned long long)lfs.detail);
    } else if (o->phase == PHASE_FAILED || o->phase == PHASE_UNSAFE) {
        snprintf(o->why, sizeof o->why, "kaiHEN's LayeredFS couldn't be set up on this console (%s, %x): games start with the game loader. "
                 "sdmc:/kaihen/layeredfs/status.txt says more.", o->phase == PHASE_UNSAFE ? "unsafe" : "failed", lfs.result);
    } else {
        snprintf(o->why, sizeof o->why, "kaiHEN is still setting up its LayeredFS (step %d). Open the menu again in a moment.", o->phase);
    }
}

// ---------------------------------------------------------------- nx2-flow's state: what a start moved
// Lines of key<tab>value: the game's folder, the donor's folder in kaiHEN's, whether the donor's own mods were set aside, the
// donor, whether saves were swapped, the saves' folder, the mods' set copied in as romfs/ (empty: none), the patches' folder copied
// in (empty: none), and whether the game's own files were a romfs/ folder.
typedef struct {
    char home[256], slot[256], mods[256], patches[256];
    u64 folder, donor;
    int kept, saves, romfs_dir;
} FlowState;

static int state_write(const FlowState *s) {
    mkdir("sdmc:/nx2-flow", 0777);
    FILE *f = fopen(FLOW_STATE, "w");
    if (!f) return -1;
    fprintf(f, "nx2-flow layered 1\nhome\t%s\nfolder\t%016llx\nkept\t%d\ndonor\t%016llx\nsaves\t%d\nslot\t%s\nmods\t%s\npatches\t%s\nromfs_dir\t%d\n",
            s->home, (unsigned long long)s->folder, s->kept, (unsigned long long)s->donor, s->saves, s->slot, s->mods, s->patches,
            s->romfs_dir);
    return fclose(f) ? -1 : 0;
}
static int state_read(FlowState *s) {
    memset(s, 0, sizeof *s);
    FILE *f = fopen(FLOW_STATE, "r");
    if (!f) return 0;
    char line[400];
    int got = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '\t');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "home")) snprintf(s->home, sizeof s->home, "%s", v), got |= 1;
        else if (!strcmp(line, "folder")) s->folder = strtoull(v, NULL, 16), got |= 2;
        else if (!strcmp(line, "kept")) s->kept = atoi(v);
        else if (!strcmp(line, "donor")) s->donor = strtoull(v, NULL, 16);
        else if (!strcmp(line, "saves")) s->saves = atoi(v);
        else if (!strcmp(line, "slot")) snprintf(s->slot, sizeof s->slot, "%s", v);
        else if (!strcmp(line, "mods")) snprintf(s->mods, sizeof s->mods, "%s", v);
        else if (!strcmp(line, "patches")) snprintf(s->patches, sizeof s->patches, "%s", v);
        else if (!strcmp(line, "romfs_dir")) s->romfs_dir = atoi(v);
    }
    fclose(f);
    return got == 3 ? 1 : -1;
}

// A folder copied file by file on the card (the mods: copied in, never moved). `skip`: a folder of the first level left out.
static int mods_errors, mods_files;
static void copy_tree(const char *from, const char *to, const char *skip, int depth) {
    if (depth > 24) return;
    DIR *d = opendir(from);
    if (!d) {
        mods_errors++;
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (skip && depth == 0 && !strcasecmp(e->d_name, skip)) continue;
        char src[FS_MAX_PATH], dst[FS_MAX_PATH];
        snprintf(src, sizeof src, "%s/%s", from, e->d_name);
        snprintf(dst, sizeof dst, "%s/%s", to, e->d_name);
        if (is_dir(src)) {
            mkdir(dst, 0777);
            copy_tree(src, dst, skip, depth + 1);
            continue;
        }
        FILE *in = fopen(src, "rb"), *out = in ? fopen(dst, "wb") : NULL;
        size_t n = 0;
        int ok = in && out;
        while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0)
            if (fwrite(buf, 1, n, out) != n) ok = 0;
        if (in && ferror(in)) ok = 0;
        if (out && fclose(out)) ok = 0;
        if (in) fclose(in);
        if (ok) mods_files++;
        else mods_errors++, remove(dst);
    }
    closedir(d);
}

static int move_back(const char *from, const char *to, int *bad) {
    if (!to[0] || !exists(from)) return 0;
    if (exists(to)) {
        // Destination was re-extracted while a previous LayeredFS copy was still staged:
        // remove the stale staged copy under /kaihen/contents/ so restore never deadlocks.
        rm_tree(from);
        if (!exists(from)) {
            say("  %s already exists; removed stale staged copy %s\n", to, from);
            return 0;
        }
    }
    if (rename(from, to)) {
        say("  %s not moved back to %s\n", from, to);
        *bad = 1;
        return -1;
    }
    return 0;
}

static int flow_put_back(void) {
    FlowState s;
    const int got = state_read(&s);
    if (got == 0) return 0;
    if (got < 0) {
        say("the state file " FLOW_STATE " can't be read: left as it is\n");
        return -1;
    }
    char at[256], from[300], to[300];
    snprintf(at, sizeof at, CONTENTS "/%016llx", (unsigned long long)s.folder);
    int bad = 0;
    snprintf(from, sizeof from, "%s/exefs", at), snprintf(to, sizeof to, "%s/exefs", s.home), move_back(from, to, &bad);
    snprintf(from, sizeof from, "%s/exefs.nsp", at), snprintf(to, sizeof to, "%s/exefs.nsp", s.home), move_back(from, to, &bad);
    snprintf(from, sizeof from, "%s/romfs.bin", at), snprintf(to, sizeof to, "%s/romfs.bin", s.home), move_back(from, to, &bad);
    snprintf(from, sizeof from, "%s/romfs", at);
    if (s.romfs_dir) snprintf(to, sizeof to, "%s/romfs", s.home), move_back(from, to, &bad);
    else if (s.mods[0]) rm_tree(from);           // (a copy of the mods: the set itself was never moved)
    if (s.patches[0] && is_dir(PATCHES)) rm_tree(PATCHES);  // (a copy too)
    if (s.mods[0] && !s.romfs_dir && exists(from)) say("  the copy of the mods, %s, couldn't all be deleted\n", from), bad = 1;
    if (!bad) {
        rmdir(at);
        if (s.kept) {
            snprintf(from, sizeof from, "%s.kept", at);
            if (rename(from, at)) say("  the donor's own mods, %s, not put back as %s\n", from, at), bad = 1;
        }
    }
    say("%s: its code and files %s from the place of %016llx\n", s.home, bad ? "NOT all moved back" : "moved back", (unsigned long long)s.folder);
    if (s.saves && swap_out_dir(s.donor, s.slot, SAVES_ROOT) < 0) bad = 1;
    if (!bad) remove(FLOW_STATE);
    return bad ? -1 : 0;
}

int lfs_in_place(void) { return exists(FLOW_STATE) || state_left(); }

int lfs_put_back(char *msg, size_t size) {
    msg[0] = 0;
    if (!lfs_in_place()) return 0;
    mkdir("sdmc:/switch/n-launcher", 0777);
    log_file = fopen("sdmc:/switch/n-launcher/layered-restore.txt", "w");
    say("putting back what an earlier start moved\n");
    const int a = flow_put_back();
    const int b = put_back();  // (nx2-layered's own: a game it left in a title's place)
    if (log_file) fclose(log_file), log_file = NULL;
    if (a < 0 || b < 0) {
        snprintf(msg, size, "What an earlier start moved couldn't all be put back, so no game is started through LayeredFS now. "
                 "sdmc:/switch/n-launcher/layered-restore.txt says what is left.");
        return -1;
    }
    return 0;
}

// ---------------------------------------------------------------- the donor
static const LfsGame *G;
static u64 host;
static char why[300];
static u64 need_save, need_journal;
static int save_first;

static int is_self(u64 d) { return folder_of(d) == folder_of(G->title); }
static int allowed(u64 d, int prefer) {
    return listed(d) && of_kind(G->kind, d, prefer) && (G->self || !is_self(d)) &&
           (!save_first || is_self(d) || save_fits(d, need_save, need_journal));
}
static u64 a_card(void) {
    for (int pass = 0; pass < (G->kind == 3 ? 2 : 1); pass++)
        for (int k = 0; k < lfs_n; k++)
            if (allowed(lfs_ids[k], pass == 0) && on_card(lfs_ids[k]) && !usable(lfs_ids[k])) return lfs_ids[k];
    for (int pass = 0; pass < (G->kind == 3 ? 2 : 1); pass++)
        for (int k = 0; k < lfs_n; k++)
            if (allowed(lfs_ids[k], pass == 0) && !usable(lfs_ids[k])) return lfs_ids[k];
    return 0;
}
static u64 pick(void) {
    const int passes = G->kind == 3 ? 2 : 1;
    if (G->mode == MODE_CURRENT || G->mode == MODE_TITLE) {
        const u64 d = G->mode == MODE_CURRENT ? host : G->chosen;
        const char *what = G->mode == MODE_CURRENT ? "The title the homebrew menu was opened over" : "The title chosen in the game's options";
        if (!d || !has(d)) {
            snprintf(why, sizeof why, "%s isn't one this console lists. Choose another in the game's options.", what);
            return 0;
        }
        if (!allowed(d, 0)) {
            if (never_donor(d)) snprintf(why, sizeof why, "%s is never used as a title to run a game in place of. Choose another.", what);
            else if (is_self(d)) snprintf(why, sizeof why, "%s is the game itself, which its options say it may not replace.", what);
            else snprintf(why, sizeof why, "%s is %s title, and %s %s Open the menu over another title, or change the game's options.",
                          what, kind_of_title(d), G->name, kind_rule(G->kind));
            return 0;
        }
        return d;
    }
    for (save_first = 1; save_first >= 0; save_first--) {
        if (G->mode == MODE_RANDOM) {
            static u64 cands[512];
            int n = 0;
            for (int pass = 0; pass < passes && !n; pass++)
                for (int k = 0; k < lfs_n; k++)
                    if (allowed(lfs_ids[k], pass == 0) && usable(lfs_ids[k])) cands[n++] = lfs_ids[k];
            if (n) {
                const u64 d = cands[randomGet64() % (u64)n];
                say("at random, of %d that can start now%s\n", n, save_first ? " with a save large enough" : "");
                save_first = 0;
                return d;
            }
        } else {
            for (int pass = 0; pass < passes; pass++) {
                const int prefer = pass == 0;
                u64 d = 0;
                if (host && has(host) && allowed(host, prefer) && usable(host)) d = host;
                for (int k = 0; k < lfs_n && !d; k++)
                    if (!is_self(lfs_ids[k]) && allowed(lfs_ids[k], prefer) && usable(lfs_ids[k])) d = lfs_ids[k];
                if (!d && has(G->title) && allowed(G->title, prefer) && usable(G->title)) d = G->title;
                if (d) {
                    save_first = 0;
                    return d;
                }
            }
        }
    }
    save_first = 0;
    const u64 card = a_card();
    if (!card)
        snprintf(why, sizeof why, "This console has no title to run it in place of: it runs in place of %s%s. Insert any such game card "
                 "and start it once from HOME (the console then knows it), or install such a game.",
                 G->kind == 1 ? "a compatibility-mode title" : G->kind == 2 ? "a native title"
                 : G->kind == 4 ? "a 32-bit compatibility-mode title with the same address space" : "an enhanced edition or a native title",
                 G->self ? "" : " other than the game itself");
    return card;
}

static u64 read_host(void) {
    u64 h = 0;
    svcGetInfo(&h, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    if ((h >> 56) == 0x04 && has(base01(h))) h = base01(h);  // (an enhanced edition: its 01 record)
    return h;
}

uint64_t lfs_host_title(void) {
    u64 h = 0;
    svcGetInfo(&h, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    return h;
}

int lfs_titles(int kind, int aspace, uint64_t game, int self, uint64_t *ids, char (*names)[80], int max) {
    if (R_FAILED(nsInitialize())) return -1;
    titles_read();
    lfs_aspace = aspace;
    lfs_self = game, lfs_by_hand = 1;  // (this list is for choosing one by hand)
    int n = 0;
    for (int pass = 0; pass < (kind == 3 ? 2 : 1); pass++)
        for (int k = 0; k < lfs_n && n < max; k++) {
            const u64 d = lfs_ids[k];
            if (!listed(d) || !of_kind(kind, d, pass == 0) || (pass == 1 && of_kind(kind, d, 1))) continue;
            if (!self && folder_of(d) == folder_of(game)) continue;
            ids[n] = d;
            name_of(d, names[n], sizeof names[n]);
            if (!names[n][0]) snprintf(names[n], sizeof names[n], "%016llx", (unsigned long long)d);
            n++;
        }
    nsExit();
    return n;
}

// ---------------------------------------------------------------- the saves (launcher.c's swap_in, with the slot's folder given)
static void back_up_saves(u64 donor) {
    char top[128];
    snprintf(top, sizeof top, SAVES_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    char old[128];
    snprintf(old, sizeof old, OLD_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    if (exists(old) && !exists(top)) {
        say("the donor's saves were copied before, by an earlier version of nx2-layered (%s): not again\n", old);
        return;
    }
    if (exists(top)) {
        say("the donor's saves were copied before (%s): not again\n", top);
        return;
    }
    mkdir(SAVES_ROOT, 0777);
    mkdir(SAVES_ROOT "/.donor-saves", 0777);
    mkdir(top, 0777);
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor, users, 16);
    if (n < 0) {
        say("the system's list of saves can't be read: the donor's saves are NOT copied\n");
        return;
    }
    for (int k = 0; k < n; k++) {
        FsFileSystem fs;
        if (R_FAILED(open_save(&users[k], 0, &fs))) continue;  // (read-only: nothing written)
        char to[192];
        user_dir(to, sizeof to, top, &users[k]);
        copy_dir(&fs, "/", to, 0);
        fsFsClose(&fs);
    }
    say("the donor's saves copied, read-only, to %s: %d\n", top, n);
}

static int swap_in(u64 donor, const char *slot) {
    char off[300];
    snprintf(off, sizeof off, "%s/nosaveswap", G->data);
    if (exists(off)) {
        say("saves: %s is there: the game saves into the donor's, and they stay there\n", off);
        return 0;
    }
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor, users, 16);
    if (n < 0) {
        say("saves: the system's list of saves can't be read: not swapped\n");
        return 0;
    }
    char cur[256], to[256];
    mkdir(SAVES_ROOT, 0777);
    mkdir(SAVES_ROOT "/.donor-saves", 0777);
    snprintf(to, sizeof to, SAVES_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    mkdir(to, 0777);
    snprintf(cur, sizeof cur, "%s/current", to);
    rm_tree(cur);
    mkdir(cur, 0777);
    for (int k = 0; k < n; k++) {
        FsFileSystem fs;
        user_dir(to, sizeof to, cur, &users[k]);
        copy_errors = 0;
        if (R_FAILED(open_save(&users[k], 0, &fs))) copy_errors++;
        else copy_dir(&fs, "/", to, 0), fsFsClose(&fs);
        if (copy_errors) {
            say("saves: the donor's save of a user couldn't be copied whole (%d errors): not swapped, nothing written\n", copy_errors);
            return 0;
        }
    }
    mkdir(slot, 0777);
    say("saves: %s\n", slot);
    int given = 0, done = 0, failed = 0;
    for (int k = 0; k < n && !failed; k++) {
        FsFileSystem fs;
        char from[300];
        user_dir(from, sizeof from, slot, &users[k]);
        if (R_FAILED(open_save(&users[k], 1, &fs))) {
            say("saves: the donor's save of a user can't be opened to write\n");
            failed = 1;
            break;
        }
        copy_errors = 0;
        if (R_FAILED(fsFsCleanDirectoryRecursively(&fs, "/"))) copy_errors++;
        if (exists(from)) copy_in(&fs, from, "/", 0), given++;
        if (R_FAILED(fsFsCommit(&fs))) copy_errors++;
        fsFsClose(&fs);
        done = k + 1;
        if (copy_errors) {
            say("saves: the game's save of a user went into the donor's with %d errors\n", copy_errors);
            failed = 1;
        }
    }
    if (failed) {  // (all or none: the ones done are given back the donor's own, from the copy just made)
        int rolled = 1;
        for (int k = 0; k < done; k++) {
            FsFileSystem fs;
            char was[256];
            user_dir(was, sizeof was, cur, &users[k]);
            copy_errors = 0;
            if (R_FAILED(open_save(&users[k], 1, &fs))) {
                rolled = 0;
                continue;
            }
            fsFsCleanDirectoryRecursively(&fs, "/");
            if (exists(was)) copy_in(&fs, was, "/", 0);
            if (R_FAILED(fsFsCommit(&fs))) copy_errors++;
            fsFsClose(&fs);
            if (copy_errors) rolled = 0;
        }
        if (rolled) {
            say("saves: not swapped; the donor's own put back as they were (the game saves into the donor's this time)\n");
            return 0;
        }
        say("saves: the donor's own couldn't all be put back now: the next start will (their copy is in %s)\n", cur);
        return 1;
    }
    say("saves: %d user(s) of the donor's; their saves copied to %s, and %d given the game's from the card (the rest start anew)\n", n, cur, given);
    return 1;
}

// ---------------------------------------------------------------- the game moved into the donor's place
static int move_in(u64 folder_id, FlowState *s) {
    char at[256], from[300], to[300];
    snprintf(at, sizeof at, CONTENTS "/%016llx", (unsigned long long)folder_of(folder_id));
    snprintf(from, sizeof from, "%s/exefs/main", G->home), snprintf(to, sizeof to, "%s/exefs.nsp", G->home);
    const int code = exists(from) || exists(to);
    snprintf(from, sizeof from, "%s/romfs.bin", G->home), snprintf(to, sizeof to, "%s/romfs", G->home);
    const int image = exists(from), loose = is_dir(to);
    if (!code || (!image && !loose)) {
        say("the game's code or files aren't in %s (exefs/main or exefs.nsp; romfs.bin or romfs/)\n", G->home);
        return -1;
    }
    if (exists("sdmc:/kaihen/layeredfs/disabled")) say("NOTE: sdmc:/kaihen/layeredfs/disabled is there: kaiHEN won't serve the game\n");
    mkdir("sdmc:/kaihen", 0777);
    mkdir(CONTENTS, 0777);
    memset(s, 0, sizeof *s);
    snprintf(s->home, sizeof s->home, "%s", G->home);
    snprintf(s->slot, sizeof s->slot, "%s", G->saves);
    s->folder = folder_of(folder_id);
    // Prefer romfs.bin over a stale leftover romfs/ directory so both are never moved together.
    const int use_loose = !image && loose;
    s->romfs_dir = use_loose;
    if (exists(at)) {  // (the donor's own mods, set aside while the game is in its place)
        snprintf(to, sizeof to, "%s.kept", at);
        if (exists(to) || rename(at, to)) {
            say("%s is there (the donor's own mods) and can't be set aside: nothing moved\n", at);
            return -1;
        }
        s->kept = 1;
        say("the donor's own mods set aside: %s\n", to);
    }
    mkdir(at, 0777);
    if (state_write(s)) {
        say("the state file can't be written: nothing moved\n");
        rmdir(at);
        if (s->kept) snprintf(to, sizeof to, "%s.kept", at), rename(to, at);
        return -1;
    }
    static const char *const parts[] = {"exefs", "exefs.nsp", "romfs.bin", "romfs"};
    for (int k = 0; k < 4; k++) {
        if (k == 3 && !use_loose) continue;
        snprintf(from, sizeof from, "%s/%s", G->home, parts[k]);
        if (!exists(from)) continue;
        snprintf(to, sizeof to, "%s/%s", at, parts[k]);
        if (rename(from, to)) {
            say("the game's %s not moved to %s\n", parts[k], to);
            flow_put_back();
            return -1;
        }
    }
    // the mods, COPIED where kaiHEN's LayeredFS reads a title's mods: their files as loose files in romfs/ (kaiHEN takes them
    // before romfs.bin's). A set laid out as AtmosphÃƒÂ¨re's (a romfs/ folder in it) gives that folder; else the set itself is the
    // RomFS's files (nx2-flow's mods/ as the game loader reads it), less its Code/ (the game loader's hooks). Its exefs/, if it has
    // one, isn't taken: it would be written over the game's own program. The copy is deleted when everything is put back; the
    // set itself is never touched. Not for a game whose own files are loose: they would be mixed.
    if (G->mods && is_dir(G->mods)) {
        if (loose) {
            say("the mods (%s) are not used: the game's own files are a romfs/ folder, which they would be mixed into\n", G->mods);
        } else {
            char src[300];
            snprintf(src, sizeof src, "%s/romfs", G->mods);
            const int atmosphere = is_dir(src);
            if (!atmosphere) snprintf(src, sizeof src, "%s", G->mods);
            snprintf(from, sizeof from, "%s/exefs", G->mods);
            if (is_dir(from)) say("the mods' exefs/ is not used: it would be written over the game's own program\n");
            snprintf(to, sizeof to, "%s/romfs", at);
            snprintf(s->mods, sizeof s->mods, "%s", G->mods);
            mods_errors = mods_files = 0;
            if (state_write(s) || mkdir(to, 0777)) {
                say("the mods (%s) couldn't be copied in: the game starts without them\n", G->mods);
                s->mods[0] = 0;
                state_write(s);
            } else {
                copy_tree(src, to, atmosphere ? NULL : "Code", 0);
                say("the mods (%s%s): %d files copied to %s%s\n", src, atmosphere ? ", laid out as AtmosphÃƒÂ¨re's" : "", mods_files, to,
                    mods_errors ? " WITH ERRORS (the card full?): some are missing" : "");
            }
        }
    }
    // the patches of the game's modules, copied where kaiHEN reads them (deleted when everything is put back)
    snprintf(from, sizeof from, "%s/exefs_patches", G->data);
    if (is_dir(from) && !exists(PATCHES)) {
        mkdir("sdmc:/kaihen/exefs_patches", 0777);
        snprintf(s->patches, sizeof s->patches, "%s", from);
        mods_errors = mods_files = 0;
        if (state_write(s) || mkdir(PATCHES, 0777)) {
            say("the patches (%s) couldn't be copied in: the game starts without them\n", from);
            s->patches[0] = 0;
            state_write(s);
        } else {
            copy_tree(from, PATCHES, NULL, 0);
            say("the patches: %d files copied to " PATCHES "%s\n", mods_files, mods_errors ? " WITH ERRORS" : "");
        }
    }
    say("the game's code and files are in %s\n", at);
    return 0;
}

// ---------------------------------------------------------------- a title's save made larger (nx2-layered's enlarge_saves)
// The title's save of each user, copied to the card first (.donor-saves/<title>/before-enlarge/<user>/; a copy that isn't whole
// leaves that user's save as it is), then made as large as the game asks (data and journal; never smaller: fsp-srv
// ExtendSaveDataFileSystem). For the title the last start found too small (lfs_launch's 2).
static u64 small_donor, small_need, small_journal;
static char small_log[300];

int lfs_enlarge(char *msg, size_t size) {
    msg[0] = 0;
    if (!small_donor) {
        snprintf(msg, size, "No title's save was found too small.");
        return -1;
    }
    const u64 donor = small_donor;
    log_file = fopen(small_log, "a");
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor, users, 16);
    const u64 need = (small_need + 0x3fff) & ~0x3fffull, jneed = (small_journal + 0x3fff) & ~0x3fffull;
    char top[160];
    snprintf(top, sizeof top, SAVES_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    mkdir(SAVES_ROOT, 0777), mkdir(SAVES_ROOT "/.donor-saves", 0777), mkdir(top, 0777);
    strcat(top, "/before-enlarge");
    mkdir(top, 0777);
    appletBeginBlockingHomeButton(0);
    int done = 0, bad = n < 0, already = 0;
    for (int k = 0; k < n; k++) {
        FsSaveDataExtraData x;
        memset(&x, 0, sizeof x);
        if (R_FAILED(fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&x, sizeof x, FsSaveDataSpaceId_User, users[k].save_data_id)) || !x.data_size) {
            say("enlarge: a user's save sizes can't be read: left as it is\n"), bad++;
            continue;
        }
        const u64 d = (u64)x.data_size > need ? (u64)x.data_size : need, j = (u64)x.journal_size > jneed ? (u64)x.journal_size : jneed;
        if (d == (u64)x.data_size && j == (u64)x.journal_size) {
            already++;
            continue;
        }
        char copy[256];
        user_dir(copy, sizeof copy, top, &users[k]);
        rm_tree(copy);
        FsFileSystem fs;
        copy_errors = 0;
        if (R_FAILED(open_save(&users[k], 0, &fs))) copy_errors++;
        else copy_dir(&fs, "/", copy, 0), fsFsClose(&fs);
        if (copy_errors) {
            say("enlarge: a user's save couldn't be copied whole first: left as it is\n"), bad++;
            continue;
        }
        const Result rc = fsExtendSaveDataFileSystem(FsSaveDataSpaceId_User, users[k].save_data_id, (s64)d, (s64)j);
        FsSaveDataExtraData y;
        memset(&y, 0, sizeof y);
        fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&y, sizeof y, FsSaveDataSpaceId_User, users[k].save_data_id);
        say("enlarge %016llx: %lld/%lld KB -> %lld/%lld KB: %x (now %lld/%lld KB)\n", (unsigned long long)donor, (long long)(x.data_size >> 10),
            (long long)(x.journal_size >> 10), (long long)(d >> 10), (long long)(j >> 10), rc, (long long)(y.data_size >> 10),
            (long long)(y.journal_size >> 10));
        if (R_FAILED(rc) || (u64)y.data_size < d || (u64)y.journal_size < j) bad++;
        else done++;
    }
    appletEndBlockingHomeButton();
    fits_forget();
    snprintf(msg, size, "%d user(s)' save enlarged to %llu KB (journal %llu KB)%s%s.%s", done, (unsigned long long)(need >> 10),
             (unsigned long long)(jneed >> 10), already ? ", the others were large enough" : "", bad ? "; SOME COULDN'T BE (the game's layered-log.txt says why)" : "",
             done ? " The copies taken first are in /nx2/.donor-saves/<title>/before-enlarge/." : "");
    if (log_file) fclose(log_file), log_file = NULL;
    small_donor = 0;
    return bad ? -1 : 0;
}

int lfs_launch(const LfsGame *g, char *msg, size_t size) {
    G = g;
    msg[0] = 0;
    char path[300];
    mkdir(g->data, 0777);
    snprintf(path, sizeof path, "%s/layered-log.txt", g->data);
    log_file = fopen(path, "w");
    say("%s (%016llx), %s, by kaiHEN's LayeredFS (nx2-flow)\nits files: %s\n", g->name, (unsigned long long)g->title, kind_name(g->kind), g->home);
    int result = -1;
    if (lfs_in_place()) {
        say("putting back what an earlier start moved\n");
        if (flow_put_back() < 0 || put_back() < 0) {
            snprintf(msg, size, "What an earlier start moved couldn't all be put back, so nothing more is done. The game's "
                     "layered-log.txt says what is left.");
            goto end;
        }
    }
    if (R_FAILED(nsInitialize())) {
        snprintf(msg, size, "The console's list of games can't be read: nothing was done.");
        goto end;
    }
    titles_read();
    need_save = g->save, need_journal = g->journal;
    if (!need_save && !need_journal && has(g->title) && save_sizes(g->title, &need_save, &need_journal))
        say("the game's save, as its installed copy's control data asks: %llu KB, journal %llu KB\n", (unsigned long long)(need_save >> 10),
            (unsigned long long)(need_journal >> 10));
    host = read_host();
    lfs_host = host;
    lfs_aspace = g->aspace;
    lfs_self = g->title;
    lfs_by_hand = g->mode == MODE_CURRENT || g->mode == MODE_TITLE;  // (kind 4: a title of unknown kind only when chosen so)
    asked_n = 0;
    say("titles on the console (with any game card it knows): %d; the menu runs over %016llx\n", lfs_n, (unsigned long long)host);
    const u64 donor = pick();
    if (!donor) {
        say("no donor: %s\n", why);
        snprintf(msg, size, "%s", why);
        nsExit();
        goto end;
    }
    char dname[256] = {0};
    name_of(donor, dname, sizeof dname);
    if (!dname[0]) snprintf(dname, sizeof dname, "the title %016llx", (unsigned long long)donor);
    // a 32-bit game in place of a title whose kind can't be read (chosen by hand): asked twice before (nx2-layered's), since in
    // place of a 64-bit title the console closes the game with an error as it starts
    if (g->kind == 4 && !is_self(donor) && !is_32bit(donor) && !g->bits_ok) {
        say("the donor's kind can't be read: it may be 64-bit\n");
        snprintf(msg, size, "Careful: whether %s is a 32-bit game can't be read on this console. This game is 32-bit, and runs only in "
                 "place of a 32-bit title: in place of a 64-bit one it won't start (the console closes it with an error; nothing is "
                 "damaged, and opening nx2-flow again puts everything back).", dname);
        nsExit();
        result = 3;
        goto end;
    }
    u64 sz = 0, jn = 0;
    if (!is_self(donor) && !g->warned && (need_save || need_journal) && save_sizes(donor, &sz, &jn) && (sz < need_save || jn < need_journal)) {
        say("the donor's save is smaller than the game's: %llu/%llu KB, journal %llu/%llu KB\n", (unsigned long long)(sz >> 10),
            (unsigned long long)(need_save >> 10), (unsigned long long)(jn >> 10), (unsigned long long)(need_journal >> 10));
        snprintf(msg, size, "%s's save (%llu KB, journal %llu KB) is smaller than this game's asks for (%llu KB, journal %llu KB). The game "
                 "saves into it and can't make it larger: saving may fail, or the game may close when it saves.", dname,
                 (unsigned long long)(sz >> 10), (unsigned long long)(jn >> 10), (unsigned long long)(need_save >> 10),
                 (unsigned long long)(need_journal >> 10));
        nsExit();
        small_donor = donor, small_need = need_save, small_journal = need_journal;
        snprintf(small_log, sizeof small_log, "%s/layered-log.txt", g->data);
        result = 2;
        goto end;
    }
    const u64 run = run_id(donor);
    const int card_out = !usable(donor);
    nsExit();
    say("the donor: %016llx, %s (runs as %016llx)%s%s\n", (unsigned long long)donor, dname, (unsigned long long)run,
        is_self(donor) ? " (the game itself)" : "", card_out ? "; its game card isn't in" : "");
    if (!is_self(donor)) back_up_saves(donor);
    FlowState s;
    if (move_in(run, &s) < 0) {
        snprintf(msg, size, "The game couldn't be put in place: its code or files couldn't be moved (a romfs.bin of 4 GB or more needs an "
                 "exFAT card). Nothing was started.");
        goto end;
    }
    if (!is_self(donor)) {
        s.donor = folder_of(donor);
        s.saves = swap_in(donor, g->saves);
        if (state_write(&s) && s.saves)
            say("saves: the state file can't be written: the swapped saves would not be put back\n");
    }
    if (card_out) {
        snprintf(msg, size, "%s is set up in place of %s, which isn't here now. In this order:\n1. Close this title: HOME, then X. Don't take "
                 "any game card out before it is closed.\n2. Insert the game card of %s (or download it).\n3. Start %s from HOME: it "
                 "starts %s.\nTo undo it instead, open nx2-flow again: it puts everything back.", g->name, dname, dname, dname, g->name);
        result = 1;
        goto end;
    }
    Result rc;
    if (folder_of(donor) == folder_of(host)) {
        rc = appletRestartProgram(NULL, 0);
        say("the program restarted (the same title): %x\n", rc);
        if (R_FAILED(rc)) rc = appletRequestLaunchApplication(donor, NULL), say("  asked to start it instead: %x\n", rc);
    } else {
        rc = appletRequestLaunchApplication(donor, NULL);
        say("asked the system to start %016llx: %x\n", (unsigned long long)donor, rc);
    }
    if (R_FAILED(rc)) {
        say("not started: the game stays in the donor's place\n");
        snprintf(msg, size, "%s is set up in place of %s, which couldn't be started from here. Close this title (HOME, then X), then start "
                 "%s from HOME: it starts %s. To undo it instead, open nx2-flow again.", g->name, dname, dname, g->name);
        result = 1;
        goto end;
    }
    say("done: the menu ends, the system starts the donor\n");
    result = 0;
end:
    if (log_file) fclose(log_file), log_file = NULL;
    return result;
}
