// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) The stand-in module: a fallback for services the console
// refuses a game. A game started over another title's description (its
// main.npdm, as tools that run a game from SD card files do) may only open
// that title's services. When it asks SM for one it may not open, SM answers
// "not allowed" (0x1015) and the game's SDK ends the game. With this module,
// only then, the game is given a session of the module's own, which answers
// every request with "done, nothing" (or what such a service says when it
// has nothing). What the game does with that service doesn't work; the game
// goes on. Every other request goes to the kernel as before.
//
// The game's kernel capabilities give it no system call to make sessions or
// events of its own, so the module's sessions are handles the kernel never
// sees: rtld runs the module's initializer before the game's main, and it
// patches the system calls in the game's SDK that take a handle (send a
// request, close, wait, clear, reset) to branch to the module first. Each
// patched call goes through a trampoline in this module (hooks.s) and
// standinSvc below. Handles that aren't the module's go to the kernel.
//
// The patches are written through RO (kaihenWriteCode), on an ldr:ro session
// attached to the game (kaihenAttachProcess), and checked: a call is
// patched only where its instruction is the one expected. When anything is
// missing (no SDK SM client, no RO session, too many calls to patch), the
// module does nothing and the game runs as it would without it.
//
// Not stood in for: services without which nothing works (graphics, input,
// file system, applets, audio and other core ones). Their refusal stays as
// SM gives it.
#include <switch.h>
#include <kaihen.h>

/// rtld keeps its record of this module here; MOD0 points at it.
__attribute__((visibility("hidden"), aligned(16))) u8 kaihenModuleObject[0x400];

// The game SDK's SM client, as in the attach module.
extern Result nnSmInitialize(void) __asm__("_ZN2nn2sm10InitializeEv")
    __attribute__((weak));
extern void nnSmFinalize(void) __asm__("_ZN2nn2sm8FinalizeEv")
    __attribute__((weak));
extern Result nnSmGetServiceHandle(Handle* out, const char* name, size_t length)
    __asm__("_ZN2nn2sm16GetServiceHandleEPNS_3svc6HandleEPKcm") __attribute__((weak));
// (N Launcher addition) The SDK's nn::oe::FinishStartupLogo: IApplicationFunctions NotifyRunning on the SDK's own applet session.
extern void nnOeFinishStartupLogo(void) __asm__("_ZN2nn2oe17FinishStartupLogoEv") __attribute__((weak));
// (N Launcher addition) The SDK's add-on content client: its aoc:u session opened by Initialize and closed by Finalize when
// the last user leaves (counted).
extern void nnAocInitialize(void) __asm__("_ZN2nn3aoc10InitializeEv") __attribute__((weak));
extern void nnAocFinalize(void) __asm__("_ZN2nn3aoc8FinalizeEv") __attribute__((weak));

// hooks.s
extern void standinEntry16(void);
extern void standinEntry12(void);
extern void standinEntry17(void);
extern void standinEntry18(void);
extern void standinEntry21(void);
extern void standinEntry22(void);
extern u32 standinTrampolines[];
#define MAX_SITES 64

/// The services the game's description lets it open, written into this
/// module's file by the tool that installs it (its data segment is stored
/// uncompressed for that): names of up to 8 bytes, zero-padded. With a list,
/// a refused service is stood in for only when no other form of it (the
/// same name with another suffix: "nifm:u" for "nifm:a") is on it, since the
/// SDK then asks for that form next. Without one, the forms SDKs ask for
/// first (":a", ":s", ":sys", ":m", ":r") are left refused.
__attribute__((used, visibility("hidden"))) volatile struct {
    char magic[16];
    u32 count;
    u32 reserved;
    char names[192][8];
} standinAllowed = {"NX2STANDIN-SAC1", 0, 0, {{0}}};

static u32 rd32(const volatile u8* p) {
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}
static void put32(u8* p, u32 v) {
    p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24);
}
static void zero(u8* p, u32 n) {
    for (u32 k = 0; k < n; k++) p[k] = 0;
}
static int starts(const char* n, const char* with) {
    for (; *with; n++, with++)
        if (*n != *with) return 0;
    return 1;
}
static int same8(const char* a, const volatile char* b) {
    for (u32 k = 0; k < 8; k++) {
        if (a[k] != b[k]) return 0;
        if (!a[k]) return 1;
    }
    return 1;
}

// ---- the module's sessions ------------------------------------------------

/// A handle of the module's: a bit set that no kernel handle has.
#define STOOD_HANDLE(h) (((u32)(h) & 0xF0000000u) == 0x40000000u)
#define STOOD 24
static struct {
    char name[9];
    u8 calls[256];  // answers to each command (its low byte), see standinAnswer
} stood[STOOD];
static u32 stood_count, stood_objects, stood_handles;
/// What each handle is: the service (its index) and the session's kind:
/// 'n' the session SM gave, 'd' that session made a domain, 's' one a
/// session handed back. Looked up by the handle's low bits.
static struct {
    u8 kind;
    u8 index;
} stood_of[1024];

static u32 stoodHandle(void) {
    return 0x40000000u | (1 + (__atomic_fetch_add(&stood_handles, 1, __ATOMIC_RELAXED) & 0x0FFFFFFFu));
}
static void stoodSet(u32 h, char kind, u32 index) {
    stood_of[h & 1023].kind = (u8)kind;
    stood_of[h & 1023].index = (u8)index;
}

#ifdef STANDIN_HOST_TEST
// (N Launcher's host test, tests/test_standin.c: the thread's message buffer is the test's)
u8* standinHostTls(void);
static u8* tls(void) { return standinHostTls(); }
#else
static u8* tls(void) {
    u8* p;
    __asm__("mrs %0, tpidrro_el0" : "=r"(p));
    return p;
}
#endif

/// The data of a message: after "SFCI" (a request) or "SFCO" (an answer).
static const u8* payload(const u8* m, const char* magic) {
    for (u32 o = 8; o < 0xF0; o += 4)
        if (m[o] == magic[0] && m[o + 1] == magic[1] && m[o + 2] == magic[2] && m[o + 3] == magic[3]) return m + o;
    return 0;
}
/// The result of an answer in the shorter (TIPC) form: the first word after
/// the header and its handles.
static u32 shortResult(const u8* m) {
    u32 at = 8;
    if (rd32(m + 4) >> 31) {
        const u32 d = rd32(m + 8);
        at = 12 + ((d & 1) ? 8 : 0) + 4 * ((d >> 1 & 15) + (d >> 5 & 15));
    }
    return at + 4 <= 0x100 ? rd32(m + at) : 0;
}

/// The services no stand-in is of use for: with nothing behind them there is
/// no picture, no pad, no file.
static int neverStood(const char* n) {
    static const char* const core[] = {"nv", "vi:", "dispdrv", "gsv", "hid", "fsp", "applet", "aud",
                                       "ldr", "sm:", "lm", "apm", "set", "time", "pl:", "ro:", "pm:"};
    for (u32 k = 0; k < sizeof core / sizeof *core; k++)
        if (starts(n, core[k])) return 1;
    return 0;
}

static int allowed(const char* name) {
    const u32 count = standinAllowed.count < 192 ? standinAllowed.count : 192;
    for (u32 k = 0; k < count; k++)
        if (same8(name, standinAllowed.names[k])) return 1;
    return 0;
}

/// Whether the SDK may still be given the service in another form, so that
/// the refusal is left as SM gave it.
static int otherFormLikely(const char* name) {
    u32 stem = 0;
    while (stem < 8 && name[stem] && name[stem] != ':') stem++;
    if (standinAllowed.count) {
        static const char* const ends[] = {"", ":u", ":user", ":a", ":s", ":r", ":m", ":su", ":sc",
                                           ":c", ":e", ":app", ":u0", ":u1", ":sys", ":t", ":d", ":p"};
        for (u32 e = 0; e < sizeof ends / sizeof *ends; e++) {
            char other[9] = {0};
            u32 n = 0;
            for (; n < stem; n++) other[n] = name[n];
            const char* end = ends[e];
            for (; *end && n < 9; end++) other[n++] = *end;
            if (n > 8) continue;
            u32 same = 1;
            for (u32 k = 0; k < 9 && same; k++) same = other[k] == name[k];
            if (!same && allowed(other)) return 1;
        }
        return 0;
    }
    const char* suffix = name + stem;
    return !__builtin_strcmp(suffix, ":a") || !__builtin_strcmp(suffix, ":s") ||
           !__builtin_strcmp(suffix, ":sys") || !__builtin_strcmp(suffix, ":m") ||
           !__builtin_strcmp(suffix, ":r");
}

/// What such a service says when it has nothing, where "done" is wrong:
/// bcat's file or folder isn't there.
static u32 stoodResult(const char* service, int first, u32 in_bytes, int reads) {
    if (starts(service, "bcat") && !first && in_bytes >= 0x40 && !reads) return 0x147a;
    return 0;
}
/// Services that answer numbers and never objects: sockets (the network is
/// down, except what needs none), name lookups (no such host), nsd.
static int stoodPlain(const char* service, u32 cmd, u32* out0, u32* out1) {
    *out0 = *out1 = 0;
    if (starts(service, "bsd")) {
        static u32 events;
        switch (cmd) {
        case 0: case 1: case 28: case 32: case 33: case 36:
        case 19: case 20: case 21: case 22: case 23: case 26:
            break;
        case 31: *out0 = 100 + (__atomic_fetch_add(&events, 1, __ATOMIC_RELAXED) & 0xFFF); break;
        case 24: *out0 = 8; break;
        case 25: *out0 = 0xFFFFFFFFu, *out1 = 35; break;
        case 5: case 6: svcSleepThread(20000000); break;
        default: *out0 = 0xFFFFFFFFu, *out1 = 50;
        }
        return 1;
    }
    if (starts(service, "sfdnsres")) {
        *out0 = 1;
        return 1;
    }
    return starts(service, "nsd");
}

/// A request on one of the module's sessions, answered in place. As in
/// nx2-relink: the first four answers to each command carry a handle of
/// either kind (a command that hands back a session or an event is asked
/// once or a few times; an SDK that expects none leaves them be), a domain
/// is given a new object's number, and a request that reads is answered
/// with nothing read.
static u32 standinAnswer(u8* m, u32 h) {
    const u32 kind = stood_of[h & 1023].kind, index = stood_of[h & 1023].index % STOOD;
    const char* service = stood[index].name;
    const u32 type = rd32(m) & 0xFFFF;
    const u8* q = payload(m, "SFCI");
    const int tipc = !q && type >= 16;
    const int domain = !tipc && kind == 'd', control = !tipc && (type == 5 || type == 7);
    const u32 cmd = q ? rd32(q + 8) : tipc ? type - 16 : ~0u;
    if (type == 2 || type == 15) return 0xF601;  // closed
    u32 copy = 0, move = 0, word = 0, object = 0, result = 0, out0 = 0, out1 = 0;
    const int plain = !control && stoodPlain(service, cmd, &out0, &out1);
    if (control) {
        if (cmd == 0) word = 0x100, stoodSet(h, 'd', index);
        else if (cmd == 1 || cmd == 2 || cmd == 4) move = stoodHandle();
        else if (cmd == 3) word = 0xFFFF;
    } else {
        u8* calls = &stood[index].calls[cmd & 255];
        const u32 w0 = rd32(m), w1 = rd32(m + 4);
        const int reads = (w0 >> 24 & 15) || (w0 >> 28 & 15) || (w1 >> 10 & 15);
        const u8* dom = domain && q && q - m >= 16 ? q - 16 : 0;
        const int first = dom ? rd32(dom + 4) == 0x100 : kind == 'n';
        const u32 in_bytes = dom ? (u32)dom[2] | (u32)dom[3] << 8
                           : q ? (w1 & 0x3FF) * 4 - (u32)(q - m - 8)
                           : tipc ? (w1 & 0x3FF) * 4 : 0;
        result = stoodResult(service, first, in_bytes, reads);
        if (domain && !reads && !result && !plain)
            object = 0x100 * (2 + (__atomic_fetch_add(&stood_objects, 1, __ATOMIC_RELAXED) & 0x3FFF));
        if (*calls < 4 && !reads && !result && !plain) {
            (*calls)++;
            copy = stoodHandle();
            if (!domain) move = stoodHandle();
        }
    }
    if (copy) stoodSet(copy, 's', index);
    if (move) stoodSet(move, control ? (domain ? 'd' : 'n') : 's', index);
    zero(m, 0x100);
    u32 o = 8;
    if (copy || move) {
        put32(m + 8, (copy ? 1u : 0) << 1 | (move ? 1u : 0) << 5);
        o = 12;
        if (copy) put32(m + o, copy), o += 4;
        if (move) put32(m + o, move), o += 4;
    }
    if (tipc) {
        put32(m + o, result);
        if (plain) put32(m + o + 4, out0), put32(m + o + 8, out1);
    } else {
        u8* d = m + ((o + 15) & ~15u);
        if (domain && !control) put32(d, object ? 1 : 0), d += 16;
        put32(d, 0x4F434653), put32(d + 8, result), put32(d + 16, control ? word : plain ? out0 : object);
        if (plain) put32(d + 20, out1);
    }
    put32(m + 4, ((copy || move) ? 0x80000000u : 0) | (0xF0 - o) / 4);
    return 0;
}

/// A request sent to the kernel. When it asked SM for a service (in either
/// form) and SM refused it, the answer is made over into a session of the
/// module's, if the service is one to stand in for.
static void aocServiceGiven(const char* name, const u8* m);  // (the add-on content service's session, below)
static u32 sendReal(u8* m, u64 size, u32 h, int user_buffer) {
    const u32 type = rd32(m) & 0xFFFF;
    const u8* q = payload(m, "SFCI");
    char name[9] = {0};
    int asks = 0;
    if (!q && type == 17) {  // TIPC: sm's GetServiceHandle, the name at the eighth byte
        asks = 1;
        for (u32 k = 0; k < 8; k++) name[k] = (char)m[8 + k];
    } else if (q && (type == 4 || type == 6) && rd32(q + 8) == 1 && q + 24 <= m + 0x100) {
        asks = 1;
        for (u32 k = 0; k < 8; k++) name[k] = (char)q[16 + k];
    }
    const u32 rc = user_buffer ? svcSendSyncRequestWithUserBuffer(m, size, h) : svcSendSyncRequest(h);
    if (rc || !asks) return rc;
    const u8* answer = payload(m, "SFCO");
    const u32 said = q ? (answer ? rd32(answer + 8) : 0) : shortResult(m);
    if (said == 0) aocServiceGiven(name, m);
    if (said != 0x1015) return rc;
    for (u32 k = 0; k < 8; k++)
        if (name[k] && (name[k] < 0x20 || name[k] >= 0x7F)) return rc;
    if (!name[0] || neverStood(name) || otherFormLikely(name)) return rc;

    u32 index = __atomic_load_n(&stood_count, __ATOMIC_RELAXED);
    int claimed = 0;
    while (index < STOOD) {
        if (__atomic_compare_exchange_n(&stood_count, &index, index + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            claimed = 1;
            break;
        }
    }
    if (!claimed) return rc;
    for (u32 k = 0; k < 9; k++) stood[index].name[k] = name[k];
    const u32 mine = stoodHandle();
    stoodSet(mine, 'n', index);
    // SM's answer as the SDK asked: a handle, and "done".
    zero(m, 0x100);
    put32(m + 8, 1u << 5), put32(m + 12, mine);
    if (q) put32(m + 4, 0x80000000u | 8), put32(m + 16, 0x4F434653);
    else put32(m + 4, 0x80000000u | 1);
    return rc;
}

// ---- the game's saves on the SD card ---------------------------------------
// A game run in another title's place saves into that title's saves, which a
// tool then has to swap with the game's own at every start. With a folder
// written here by the tool that installs the module (standinSaves.dir, an SD
// path: the game's slot of saves, one folder per user in it), the game's own
// account saves are served from that folder instead, and the title's saves
// are never touched.
//
// The SD card is opened at start through HEN (a game's description has no SD
// permission; RO gives an attached module a HEN session, and HEN a clone of
// its file system root). Then a request to open the account save of a user
// (fsp-srv OpenSaveDataFileSystem, 51, or its read-only form, 53) is answered
// here with a file system of the module's own. What the game asks of it is
// sent on to the SD card's file system with "<dir>/<user id>" put before each
// path; the files and directories the card hands back are the card's own, so
// reads and writes go straight to it. Whether the SDK speaks to fsp-srv as a
// domain (objects are numbers in one session) or not (objects are sessions) is
// told from each request, and both are served.
//
// Other save data (device, BCAT, another program's) and everything
// else go to fsp-srv as before. (N Launcher addition: the game's temporary
// storage, space 3 and kind 4, is served too, from "lfs-temporary" beside the
// saves' folder, emptied at each start as the system's is; and its cache
// storage, kind 5, each index from "lfs-cache/<index>" there, kept; and the
// applet's CreateCacheStorage is answered "done" (cacheCreateTry). A title
// whose control data asks for neither has neither, and a game that needs them
// ends; the title's own cache storage is then left alone.)
// The tool no longer swaps the
// saves when it sets a folder, so the module must not let the game reach the
// title's own: when a folder is set and the SDK's calls couldn't be patched,
// the game is ended as it starts (standinInit); when the card can't be
// opened, the account save is answered "not there".
__attribute__((used, visibility("hidden"))) volatile struct {
    char magic[16];
    char dir[0x200];
    u64 title;  // the game's own id, for a save asked by id (0: not told)
} standinSaves = {"NX2STANDIN-SAV1", {0}, 0};

#define SAVE_HANDLE(h) (((u32)(h) & 0xF0000000u) == 0x50000000u)
#define SAVE_OBJECT(id) (((u32)(id) & 0xFFFF0000u) == 0x4E580000u)
#define SAVE_SLOTS 192
#define SAVE_USERS 32
#define SAVE_NONE 0x7D402u  // 2002-1002, the file system's "not there"
#define SFCI 0x49434653u
#define SFCO 0x4F434653u
enum { SaveFree, SaveFs, SaveObject };
static struct {
    u8 kind;
    u8 user;
    Handle real;  // SaveObject: the card's file or directory
} save_slots[SAVE_SLOTS];
static struct {
    u64 lo, hi;
    u8 type;             // the save's kind: 1 a user's account save, 4 the temporary storage, 5 a cache storage (lo: its index)
    u8 ready;            // its folder is on the card
    char prefix[0x230];  // "<dir>/<user id>", the temporary storage's folder or "<save_cache>/<index>"
} save_users[SAVE_USERS];
static u32 save_user_count;
static Handle save_sd;  // the SD card's file system
static Handle card_sd;  // the same, kept whenever the card was opened (the saves', the log's or the add-on content's)
static int save_state;  // 0: no folder set; 1: served; 2: a folder set, and the card not reached
static u8 save_lock;
static char save_temp[0x230];   // the temporary storage's folder: "<the saves' folder's parent>/lfs-temporary" ("": not served)
static char save_cache[0x230];  // the cache storage's folder: "<the saves' folder's parent>/lfs-cache" ("": not served)

static void saveTake(void) {
    // (a moment's sleep after a few tries: a yield alone never lets a thread of lower priority on the same core go on)
    for (u32 tries = 0; __atomic_test_and_set(&save_lock, __ATOMIC_ACQUIRE); tries++) svcSleepThread(tries < 4 ? 0 : 100000);
}
static void saveGive(void) { __atomic_clear(&save_lock, __ATOMIC_RELEASE); }
static u64 rd64(const u8* p) { return (u64)rd32(p) | (u64)rd32(p + 4) << 32; }

/// A request on the card's file system naming one path (2 CreateDirectory, 4 DeleteDirectoryRecursively); its result
/// (CreateDirectory, there already: 2002-0002). Uses the thread's message buffer: only called when the game's request
/// in it has been read.
__attribute__((noinline)) static Result saveOnPath(u32 cmd, const char* path) {
    char p[0x301];
    u32 n = 0;
    for (; path[n] && n < sizeof p - 1; n++) p[n] = path[n];
    for (u32 k = n; k < sizeof p; k++) p[k] = 0;
    Service sd;
    serviceCreate(&sd, save_sd);
    return serviceDispatch(&sd, cmd, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In}, .buffers = {{p, sizeof p}});
}
static Result saveMkdir(const char* path) { return saveOnPath(2, path); }

/// The folder of a save (type 1: the user lo/hi's account save; 4: the temporary storage; 5: the cache storage of index
/// lo): its place in save_users, or -1. Made on the card; a folder that can't be made isn't served (and is tried again
/// when asked).
static int saveUser(u8 type, u64 lo, u64 hi) {
    if (type == 9 || (type == 4 && !save_temp[0]) || (type == 5 && !save_cache[0])) return -1;  // (9: answered "not there")
    saveTake();
    int at = -1;
    for (u32 k = 0; k < save_user_count; k++)
        if (save_users[k].type == type && save_users[k].lo == lo && save_users[k].hi == hi) at = (int)k;
    if (at < 0 && save_user_count < SAVE_USERS) {
        at = (int)save_user_count++;
        char* p = save_users[at].prefix;
        u32 n = 0;
        if (type == 4) {
            for (; save_temp[n] && n < sizeof save_temp - 1; n++) p[n] = save_temp[n];
        } else if (type == 5) {
            for (; save_cache[n] && n < sizeof save_cache - 1; n++) p[n] = save_cache[n];
            p[n++] = '/';
            for (int shift = 12; shift >= 0; shift -= 4) p[n++] = "0123456789abcdef"[(lo >> shift) & 15];
        } else {
            for (; standinSaves.dir[n] && n < sizeof standinSaves.dir - 1; n++) p[n] = standinSaves.dir[n];
            p[n++] = '/';
            for (int half = 0; half < 2; half++)
                for (int shift = 60; shift >= 0; shift -= 4) p[n++] = "0123456789abcdef"[((half ? lo : hi) >> shift) & 15];
        }
        p[n] = 0;
        save_users[at].lo = lo, save_users[at].hi = hi, save_users[at].type = type, save_users[at].ready = 0;
    }
    const int ready = at >= 0 && save_users[at].ready;
    saveGive();
    if (at < 0) return -1;
    if (!ready) {
        if (type == 5) saveMkdir(save_cache);  // (its parent first: there already, 2002-0002, is fine)
        const Result rc = saveMkdir(save_users[at].prefix);
        if (R_FAILED(rc) && rc != 0x402) return -1;
        save_users[at].ready = 1;
    }
    return at;
}

static int saveSlot(u8 kind, u8 user, Handle real) {
    saveTake();
    int at = -1;
    for (int k = 0; k < SAVE_SLOTS && at < 0; k++)
        if (save_slots[k].kind == SaveFree) at = k;
    if (at >= 0) save_slots[at].kind = kind, save_slots[at].user = user, save_slots[at].real = real;
    saveGive();
    return at;
}

/// The data of a request: where it starts (16-aligned from the message).
static u8* saveData(u8* m, const HipcParsedRequest* req) {
    const u8* d = (const u8*)req->data.data_words;
    return m + (((u64)(d - m) + 15) & ~15ull);
}

/// The paths of a request to the save's file system (its pointer buffers),
/// given the user's folder before them. At most two (a rename's). 0 when one
/// doesn't fit: the request is then not sent on (cut short, it would name
/// another file).
static int savePaths(HipcParsedRequest* req, const char* prefix, char (*paths)[0x301]) {
    const u32 count = req->meta.num_send_statics < 2 ? req->meta.num_send_statics : 2;
    for (u32 k = 0; k < count; k++) {
        HipcStaticDescriptor* desc = &req->data.send_statics[k];
        const char* said = hipcGetStaticAddress(desc);
        const u64 size = hipcGetStaticSize(desc);
        char* p = paths[k];
        u32 n = 0;
        for (; prefix[n] && n < 0x300; n++) p[n] = prefix[n];
        // (the save's root, "/", is the user's folder itself)
        const int root = said && size >= 2 && said[0] == '/' && !said[1];
        for (u64 j = 0; said && !root && j < size && said[j]; j++) {
            if (n >= 0x300) return 0;
            p[n++] = said[j];
        }
        for (u32 j = n; j < 0x301; j++) p[j] = 0;
        *desc = hipcMakeSendStatic(p, 0x301, (u8)desc->index);
    }
    return 1;
}

/// An answer with no domain: a result, and a session when there is one.
static void saveAnswerPlain(u8* m, u32 result, u32 session) {
    zero(m, 0x100);
    if (session) {
        put32(m + 4, 0x80000000u | 8), put32(m + 8, 1u << 5), put32(m + 12, session);
    } else {
        put32(m + 4, 6);
    }
    put32(m + 16, SFCO), put32(m + 24, result);
}
/// An answer with no domain and no session: a result and what it carries.
static void saveAnswerPlainData(u8* m, u32 result, const u8* raw, u32 raw_size) {
    zero(m, 0x100);
    if (raw_size > 0xD0) raw_size = 0xD0;
    put32(m + 4, (8 + 16 + raw_size + 3) / 4);
    put32(m + 16, SFCO), put32(m + 24, result);
    for (u32 k = 0; k < raw_size; k++) m[32 + k] = raw[k];
}
/// An answer in a domain: a result, what it carries, and an object's number
/// when there is one (right after the answer's header).
static void saveAnswerDomain(u8* m, u32 result, const u8* raw, u32 raw_size, u32 object) {
    zero(m, 0x100);
    if (raw_size > 0xD0) raw_size = 0xD0;
    put32(m + 16, object ? 1 : 0);
    put32(m + 32, SFCO), put32(m + 40, result);
    for (u32 k = 0; k < raw_size && !object; k++) m[48 + k] = raw[k];
    if (object) put32(m + 48, object);
    put32(m + 4, (8 + 16 + 16 + (object ? 4 : raw_size) + 3) / 4);
}

/// Whether what follows a request's header opens a save the module serves: the space, then the save's attribute: the
/// program at 0 (the game itself: none, or its own id), the user at 8, the system save's id at 0x18, its kind at 0x20,
/// its rank at 0x21 and index at 0x22. 1: a user's account save (space 1, kind 1, a user, index 0); 4: the temporary
/// storage (space 3, kind 4, no user, index 0); 5: a cache storage (space 1 or 2, the console's memory or the card, kind 5,
/// no user; *lo its index); 9: another program's save in the user's space (space 1), answered "not there" as when the
/// user has none: the game's own description may let it read that program's saves (TotK reads BotW's), the title's
/// doesn't, and fsp-srv's "permission denied" (2002-6400) ends the game where "not there" doesn't; nothing is opened;
/// 0: none of them. A program of the game's own application (an id that differs from the game's in its low 12 bits
/// only, as a multi-program title's programs do) is the game itself.
static int saveAsked(const u8* raw, u64* lo, u64* hi) {
    const u8* attr = raw + 8;
    const u64 program = rd64(attr);
    const u32 index = (u32)attr[0x22] | (u32)attr[0x23] << 8;
    *lo = rd64(attr + 8), *hi = rd64(attr + 16);
    if (attr[0x21] || rd64(attr + 0x18)) return 0;
    if (program && standinSaves.title && ((program ^ standinSaves.title) & ~0xFFFull)) return raw[0] == 1 ? 9 : 0;
    if (raw[0] == 1 && attr[0x20] == 1 && (*lo | *hi) && !index) return 1;
    if (raw[0] == 3 && attr[0x20] == 4 && !(*lo | *hi) && !index) return 4;
    if ((raw[0] == 1 || raw[0] == 2) && attr[0x20] == 5 && !(*lo | *hi)) {
        *lo = index, *hi = 0;
        return 5;
    }
    return 0;
}

static u32 saveSend(u8* m, u64 size, Handle to, int user_buffer) {
    return user_buffer ? svcSendSyncRequestWithUserBuffer(m, size, to) : svcSendSyncRequest(to);
}

/// A request to one of the module's objects in the game's fsp-srv domain,
/// sent to the card's own object without the domain's header, and its answer
/// made a domain's again.
__attribute__((noinline)) static u32 saveDomain(u8* m, u64 size, int user_buffer, HipcParsedRequest* req, u8* d, u32 object) {
    const u32 at = object & 0xFFFF;
    if (at >= SAVE_SLOTS || save_slots[at].kind == SaveFree) {
        saveAnswerDomain(m, SAVE_NONE, 0, 0, 0);
        return 0;
    }
    char paths[2][0x301];
    const int fs = save_slots[at].kind == SaveFs;
    const Handle real = fs ? save_sd : save_slots[at].real;
    // the domain's 16 bytes out: what follows them moved down, four words fewer
    u32 lists = req->meta.num_recv_statics;
    if (lists == HIPC_AUTO_RECV_STATIC) lists = 1;
    u8* end = (u8*)req->data.data_words + 4 * req->meta.num_data_words + 8 * lists;
    const u64 limit = user_buffer ? size : 0x100;
    if (end > m + limit || d + 32 > end || req->meta.num_data_words < 8 ||
        (fs && !savePaths(req, save_users[save_slots[at].user % SAVE_USERS].prefix, paths))) {
        saveAnswerDomain(m, SAVE_NONE, 0, 0, 0);
        return 0;
    }
    const u32 token = rd32(d + 12);  // (a request with a context: its token goes with it)
    for (u8* p = d; p + 16 < end; p++) p[0] = p[16];
    put32(d + 12, token);
    u32 w1 = rd32(m + 4);
    const u32 list_at = w1 >> 20 & 0x7FF;  // (where the receive list is, in words, when the SDK says so)
    w1 = (w1 & ~0x3FFu) | ((req->meta.num_data_words - 4) & 0x3FF);
    if (list_at >= 4) w1 = (w1 & ~(0x7FFu << 20)) | (list_at - 4) << 20;
    put32(m + 4, w1);
    const u32 rc = saveSend(m, size, real, user_buffer);
    if (rc) return rc;
    const HipcResponse answer = hipcParseResponse(m);
    const u8* words = (const u8*)answer.data_words;
    const u8* s = m + (((u64)(words - m) + 15) & ~15ull);
    u8 raw[0xD0];
    u32 result = SAVE_NONE, made = 0, raw_size = 0;
    if (s + 16 <= m + limit && rd32(s) == SFCO) {
        result = rd32(s + 8);
        const s64 had = (s64)answer.num_data_words * 4 - (s64)(s - words) - 16;
        raw_size = had < 0 ? 0 : had > (s64)sizeof raw ? (u32)sizeof raw : (u32)had;
        if (s + 16 + raw_size > m + limit) raw_size = 0;
        for (u32 k = 0; k < raw_size; k++) raw[k] = s[16 + k];
    }
    if (answer.num_move_handles) {
        const Handle given = answer.move_handles[0];
        const int slot = result ? -1 : saveSlot(SaveObject, 0, given);
        if (slot < 0) {
            svcCloseHandle(given);
            if (!result) result = SAVE_NONE;
        } else {
            made = 0x4E580000u | (u32)slot;
        }
    }
    saveAnswerDomain(m, result, raw, raw_size, made);
    return 0;
}

/// A request to the save's file system as a session of its own: its paths
/// given the user's folder, and sent to the card's file system as it is.
/// The session's own commands are answered here, since the card's file system
/// is one session shared by every user's save: a copy of the session is
/// another of the module's (the same user), how large a buffer it takes is
/// the card's to say, and it is never made a domain.
/// (Apart, as saveDomain is, so that the room for the paths is taken from the
/// stack only when a save is really asked of.)
__attribute__((noinline)) static u32 saveSession(u8* m, u64 size, int user_buffer, u32 at) {
    HipcParsedRequest req = hipcParseRequest(m);
    const u32 type = req.meta.type;
    if (type == 5 || type == 7) {
        const u8* d = saveData(m, &req);
        const u32 cmd = d + 16 <= m + (user_buffer ? size : 0x100) && rd32(d) == SFCI ? rd32(d + 8) : ~0u;
        if (cmd == 3) return saveSend(m, size, save_sd, user_buffer);
        if (cmd == 2 || cmd == 4) {
            const int slot = saveSlot(SaveFs, save_slots[at].user, 0);
            if (slot < 0) saveAnswerPlain(m, SAVE_NONE, 0);
            else saveAnswerPlain(m, 0, 0x50000000u | (u32)slot);
            return 0;
        }
        saveAnswerPlain(m, SAVE_NONE, 0);
        return 0;
    }
    char paths[2][0x301];
    if (!savePaths(&req, save_users[save_slots[at].user % SAVE_USERS].prefix, paths)) {
        saveAnswerPlain(m, SAVE_NONE, 0);
        return 0;
    }
    return saveSend(m, size, save_sd, user_buffer);
}

/// A request the SDK sends, looked at for the saves. 1: answered here (*out is
/// what the system call returns); 0: not the module's.
__attribute__((noinline)) static int savesTry(u8* m, u64 size, u32 h, int user_buffer, u32* out) {
    if (!save_state) return 0;
    const u32 type = rd32(m) & 0xFFFF;
    if (SAVE_HANDLE(h)) {  // the save's file system, as a session of its own
        const u32 at = h & 0xFFFF;
        if (type == 2 || at >= SAVE_SLOTS || save_slots[at].kind != SaveFs) {
            *out = 0xF601;
            return 1;
        }
        *out = saveSession(m, size, user_buffer, at);
        return 1;
    }
    if (type != 4 && type != 6) return 0;
    HipcParsedRequest req = hipcParseRequest(m);
    u8* d = saveData(m, &req);
    const u8* end = (const u8*)req.data.data_words + 4 * req.meta.num_data_words;
    if (end > m + (user_buffer ? size : 0x100) || d + 16 > end) return 0;
    // (a request to open a save brings nothing but its numbers: no buffer, no handle, no process id)
    const int bare = !(rd32(m) >> 16) && !(rd32(m + 4) >> 31);
    u64 lo, hi;
    int asked;
    if (rd32(d) == SFCI) {  // no domain
        const u32 cmd = rd32(d + 8);
        if ((cmd != 51 && cmd != 53) || !bare || d + 16 + 0x48 > end || d + 16 + 0x48 + 16 < end || !(asked = saveAsked(d + 16, &lo, &hi))) return 0;
        const int user = save_state == 1 ? saveUser((u8)asked, lo, hi) : -1;
        const int slot = user < 0 ? -1 : saveSlot(SaveFs, (u8)user, 0);
        if (slot < 0) saveAnswerPlain(m, SAVE_NONE, 0);
        else saveAnswerPlain(m, 0, 0x50000000u | (u32)slot);
        *out = 0;
        return 1;
    }
    if (d[0] == 2 && SAVE_OBJECT(rd32(d + 4))) {  // an object of the module's closed
        const u32 at = rd32(d + 4) & 0xFFFF;
        if (at < SAVE_SLOTS) {
            saveTake();
            const u8 kind = save_slots[at].kind;
            const Handle real = save_slots[at].real;
            save_slots[at].kind = SaveFree;
            saveGive();
            if (kind == SaveObject) svcCloseHandle(real);
        }
        zero(m, 0x100);
        *out = 0;
        return 1;
    }
    if (d[0] != 1 || d + 32 > end || rd32(d + 16) != SFCI) return 0;
    const u32 object = rd32(d + 4);
    if (SAVE_OBJECT(object)) {
        *out = saveDomain(m, size, user_buffer, &req, d, object);
        return 1;
    }
    const u32 cmd = rd32(d + 24);
    // (in a domain: no object brought, and the header's own count of what follows it: the request's 16 bytes and the 0x48)
    if ((cmd != 51 && cmd != 53) || !bare || d[1] || (d[2] | d[3] << 8) != 0x58 || d + 32 + 0x48 > end || !(asked = saveAsked(d + 32, &lo, &hi))) return 0;
    const int user = save_state == 1 ? saveUser((u8)asked, lo, hi) : -1;
    const int slot = user < 0 ? -1 : saveSlot(SaveFs, (u8)user, 0);
    if (slot < 0) saveAnswerDomain(m, SAVE_NONE, 0, 0, 0);
    else saveAnswerDomain(m, 0, 0, 0, 0x4E580000u | (u32)slot);
    *out = 0;
    return 1;
}

/// (N Launcher addition) Whether the 0x18 bytes of a request are a CreateCacheStorage's: a u16 index (below 256), six
/// bytes of padding (zero), then the size and the journal's size, s64 each, in whole 16 KiB blocks as fs requires.
static int cacheCreateAsked(const u8* raw) {
    const u64 size = rd64(raw + 8), journal = rd64(raw + 16);
    for (u32 k = 1; k < 8; k++)
        if (raw[k]) return 0;
    return size && !(size & 0x3FFF) && !(journal & 0x3FFF) && size < (1ull << 40) && journal < (1ull << 40);
}
/// (N Launcher addition) The applet's CreateCacheStorage (IApplicationFunctions 27), answered here when the module serves
/// the cache storage from the card: done, on the console's memory (target 1), nothing more needed. The applet refuses it
/// for a title whose control data has no cache storage (0x2F6A02), and the game ends. The applet's session isn't known by
/// name (the SDK opens it before this module starts), so the request is told from other services' 27 by its form: no
/// buffer, handle or process id, exactly those 0x18 bytes (cacheCreateAsked), and not on a session of the module's.
/// 1: answered (*out is what the system call returns); 0: not the module's.
__attribute__((noinline)) static int cacheCreateTry(u8* m, u64 size, int user_buffer, u32* out) {
    if (save_state != 1 || !save_cache[0]) return 0;
    const u32 type = rd32(m) & 0xFFFF;
    if ((type != 4 && type != 6) || (rd32(m) >> 16) || (rd32(m + 4) >> 31)) return 0;
    HipcParsedRequest req = hipcParseRequest(m);
    u8* d = saveData(m, &req);
    const u8* end = (const u8*)req.data.data_words + 4 * req.meta.num_data_words;
    if (end > m + (user_buffer ? size : 0x100) || d + 16 > end) return 0;
    static const u8 done[16] = {1};  // the target (1: the console's memory), padding, the size still needed (none)
    if (rd32(d) == SFCI) {  // no domain
        if (rd32(d + 8) != 27 || d + 16 + 0x18 > end || d + 16 + 0x18 + 16 < end || !cacheCreateAsked(d + 16)) return 0;
        saveAnswerPlainData(m, 0, done, sizeof done);
        *out = 0;
        return 1;
    }
    if (d[0] != 1 || d[1] || (d[2] | d[3] << 8) != 0x10 + 0x18 || SAVE_OBJECT(rd32(d + 4)) || d + 32 + 0x18 > end ||
        rd32(d + 16) != SFCI || rd32(d + 24) != 27 || !cacheCreateAsked(d + 32))
        return 0;
    saveAnswerDomain(m, 0, done, sizeof done, 0);
    *out = 0;
    return 1;
}

// ---- the game's add-on content on the SD card (N Launcher addition) ----------
// A game asks the add-on content service (aoc:u) which of its add-on content there is, then opens each one's data with the
// file system's OpenDataStorageByDataId (fsp-srv 202; its id: the game's + 0x1000 + its index) and reads it as a storage. Run
// in another title's place, the service answers with that title's add-on content (none of the game's). With a folder written
// here by the tool that installs the module (standinAoc: the folder, the game's id, the indexes), each one's data is a folder
// of parts on the card, "<dir>/<index, 4 hex digits>/00", "01", ... (FAT32 keeps no file of 4 GiB): the service's count,
// list, base id and preparation are answered here with those (its other commands, its event and the objects it hands out,
// stay the service's), and a request for one of those ids is answered with a storage of the module's own, read from the parts.
// What the service is told when a game mounts or unmounts added content, or checks it is mounted, isn't sent: it knows nothing
// of content on the card, and answered the check with an error the SDK ended the game on (nx2-relink issue 25, found with the
// loader's same answers). With the game's id and no add-on content (turned off in the menu), the service's count and list are
// answered with none: the game runs as without its add-on content (the title's own, the service's answer, aren't the game's).
__attribute__((used, visibility("hidden"))) volatile struct {
    char magic[16];
    char dir[0x200];  // the folder, as kaiHEN takes it, without "sdmc:"
    u64 application;  // the game's own id; its add-on content's base id is this + 0x1000
    u32 count;
    u32 reserved;
    u16 index[64];
} standinAoc = {"NX2STANDIN-AOC1", {0}, 0, 0, 0, {0}};
_Static_assert(__builtin_offsetof(__typeof__(standinAoc), application) == 0x210 && __builtin_offsetof(__typeof__(standinAoc), count) == 0x218 &&
                   __builtin_offsetof(__typeof__(standinAoc), index) == 0x220 && sizeof standinAoc == 0x2A0,
               "the layout N Launcher writes (src/lfs/lfs_core.h, standin_in)");

#define AOC_OBJECT(id) (((u32)(id) & 0xFFFF0000u) == 0x4E410000u)  // "NA": a storage of the module's in fsp-srv's domain
#define AOC_HANDLE(h) (((u32)(h) & 0xF0000000u) == 0x60000000u)
#define AOC_STORAGES 16
#define AOC_PARTS 64
static struct {
    u8 used;
    u16 index;
    u32 parts;
    u64 size;
    Handle files[AOC_PARTS];
    u64 sizes[AOC_PARTS];
} aoc_store[AOC_STORAGES];
static Handle aoc_session;  // the game's aoc:u session (0: not seen)
static u32 aoc_root;        // its object when the SDK made it a domain (0: not a domain)

static void logLine(const char* text);                  // (the log, below)
static void logLineHex(const char* text, u32 value);
static void logLineHex4(const char* text, u64 a, u64 b, u64 c, u64 d);
static int logging(void);  // (the log on)
static u32 aocCount(void) { return standinAoc.count < 64 ? standinAoc.count : 64; }
static int aocOn(void) { return standinAoc.application != 0; }  // (with none on the card: the game told it has none)
/// The SM answer to a request for "aoc:u" (exactly that name): its session kept, to be told from the others.
static void aocServiceGiven(const char* name, const u8* m) {
    if (!aocOn() || name[0] != 'a' || name[1] != 'o' || name[2] != 'c' || name[3] != ':' || name[4] != 'u' || name[5]) return;
    if (!(rd32(m + 4) >> 31)) return;
    const u32 d = rd32(m + 8);
    const u32 at = 12 + ((d & 1) ? 8 : 0) + 4 * (d >> 1 & 15);  // (the copied handles first, then the moved ones)
    if (!(d >> 5 & 15) || at + 4 > 0x100) return;
    aoc_session = rd32(m + at), aoc_root = 0;
    logLineHex("add-on content: the game's aoc:u session: ", aoc_session);
}
/// The SDK opens aoc:u as it starts (nninitInitializeSdkModule calls nn::aoc::Initialize), before the module patches its
/// calls: SM's answer that tells the service's session is never seen and the game's requests all go to the console's
/// service. With add-on content on the card, the SDK's client is closed and opened again (with the calls patched), so it
/// asks SM again and that session is the one its requests use from then on. Before the game's main: no request in flight.
/// A client also used by the game itself (counted twice) stays open: then the console's service answers, as before.
static void aocReconnect(void) {
    if (!aocOn() || (aocCount() && !card_sd) || aoc_session || !nnAocInitialize || !nnAocFinalize) return;
    nnAocFinalize();
    nnAocInitialize();
    if (!aoc_session) logLine("add-on content: the SDK's aoc:u session wasn't opened again here: the console's service answers the game");
}
/// Where an add-on content's data id is one of those on the card: its place in standinAoc.index, or -1. The id the SDK builds
/// from the service's base id (answered here: the game's) and the index; or, as the NUP loader takes it, any id but the
/// system's own data with one of those indexes in its last digits.
static int aocWhich(u64 id) {
    const u64 base = standinAoc.application + 0x1000;
    const u64 high = id >> 12;
    const int ours = (id & ~0xFFFull) == base;
    if (!ours && (high == 0x0100000000000ull || high == 0x0400000000000ull)) return -1;
    for (u32 k = 0; k < aocCount(); k++)
        if ((id & 0xFFF) == standinAoc.index[k]) return (int)k;
    return -1;
}
static void aocClose(u32 slot) {
    if (slot >= AOC_STORAGES) return;
    saveTake();
    const int was = aoc_store[slot].used;
    aoc_store[slot].used = 0;
    saveGive();
    if (!was) return;
    for (u32 k = 0; k < aoc_store[slot].parts; k++) svcCloseHandle(aoc_store[slot].files[k]);
    aoc_store[slot].parts = 0;
}
/// A storage of one add-on content's parts, opened on the card: its slot, or -1. Uses the thread's message buffer.
__attribute__((noinline)) static int aocOpen(u32 which) {
    if (!card_sd || which >= aocCount()) return -1;
    int slot = -1;
    saveTake();
    for (u32 k = 0; k < AOC_STORAGES && slot < 0; k++)
        if (!aoc_store[k].used) slot = (int)k, aoc_store[k].used = 1;
    saveGive();
    if (slot < 0) return -1;
    aoc_store[slot].index = standinAoc.index[which], aoc_store[slot].parts = 0, aoc_store[slot].size = 0;
    char path[0x301];
    u32 n = 0;
    for (; standinAoc.dir[n] && n < sizeof standinAoc.dir - 1 && n < 0x2E0; n++) path[n] = standinAoc.dir[n];
    path[n++] = '/';
    for (int shift = 12; shift >= 0; shift -= 4) path[n++] = "0123456789abcdef"[(standinAoc.index[which] >> shift) & 15];
    path[n++] = '/';
    Service fs;
    serviceCreate(&fs, card_sd);
    for (u32 part = 0; part < AOC_PARTS; part++) {
        path[n] = (char)('0' + part / 10), path[n + 1] = (char)('0' + part % 10);
        for (u32 z = n + 2; z < sizeof path; z++) path[z] = 0;
        Service file = {0};
        const u32 mode = FsOpenMode_Read;
        if (R_FAILED(serviceDispatchIn(&fs, 8, mode, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                                       .buffers = {{path, sizeof path}}, .out_num_objects = 1, .out_objects = &file)))
            break;  // OpenFile: the parts end where one isn't there
        s64 size = 0;
        if (R_FAILED(serviceDispatchOut(&file, 4, size)) || size <= 0) {  // GetSize
            svcCloseHandle(file.session);
            break;
        }
        aoc_store[slot].files[part] = file.session, aoc_store[slot].sizes[part] = (u64)size;
        aoc_store[slot].size += (u64)size, aoc_store[slot].parts = part + 1;
    }
    if (!aoc_store[slot].parts) {
        aocClose((u32)slot);
        return -1;
    }
    return slot;
}
/// Bytes of a storage into the game's buffer, across its parts: 0, or the file system's error. A read that starts inside and
/// runs past the end gets zeros there (the console's storage of a content is its section, padded past the data).
__attribute__((noinline)) static u32 aocRead(u32 slot, u64 offset, u8* to, u64 size) {
    const u64 total = aoc_store[slot].size;
    if (offset > total) {
        logLineHex4("add-on content: a read past the end refused (offset size total): ", offset, size, total, 0);
        return 0x2EE202;  // (fs: out of range)
    }
    if (size > total - offset) {
        logLineHex4("add-on content: a read running past the end, zeros there (offset size total): ", offset, size, total, 0);
        for (u64 k = total - offset; k < size; k++) to[k] = 0;
        size = total - offset;
    }
    u64 start = 0;
    for (u32 k = 0; k < aoc_store[slot].parts && size; k++) {
        const u64 part = aoc_store[slot].sizes[k];
        if (offset >= start + part) {
            start += part;
            continue;
        }
        const u64 at = offset - start, take = size < part - at ? size : part - at;
        Service file;
        serviceCreate(&file, aoc_store[slot].files[k]);
        const struct {
            u32 option;
            u32 pad;
            s64 offset;
            s64 size;
        } in = {0, 0, (s64)at, (s64)take};
        s64 got = 0;
        const Result rc = serviceDispatchInOut(&file, 0, in, got,
                                               .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out | SfBufferAttr_HipcMapTransferAllowsNonSecure},
                                               .buffers = {{to, take}});  // IFile Read
        if (R_FAILED(rc) || (u64)got != take) {
            logLineHex4("add-on content: a part's read failed (part offset size result/read): ", k, at, take,
                        R_FAILED(rc) ? rc : (u64)got);
            return R_FAILED(rc) ? rc : 0x2EE202;
        }
        to += take, offset += take, size -= take, start += part;
    }
    if (size) logLineHex4("add-on content: the parts ended before the data (left offset total): ", size, offset, total, 0);
    return size ? 0x2EE202 : 0;
}
/// The game's buffer a request's answer fills (an array, the bytes read): its mapped buffer when it has room, else its first
/// receive static (a pointer buffer: the SDK picks one for a small array, its "auto select", and leaves the mapped one empty);
/// the kernel would copy the answer's bytes there, the module writes them itself, in the same process. NULL when none.
static u8* outBuffer(const HipcParsedRequest* req, u64* size) {
    if (req->meta.num_recv_buffers && hipcGetBufferSize(&req->data.recv_buffers[0])) {
        *size = hipcGetBufferSize(&req->data.recv_buffers[0]);
        return (u8*)hipcGetBufferAddress(&req->data.recv_buffers[0]);
    }
    if (req->meta.num_recv_statics && req->meta.num_recv_statics != HIPC_AUTO_RECV_STATIC && req->data.recv_list) {
        const HipcRecvListEntry* e = &req->data.recv_list[0];
        *size = e->size;
        return (u8*)(uintptr_t)((u64)e->address_low | (u64)e->address_high << 32);
    }
    *size = 0;
    return 0;
}
/// (With the log on) the add-on content's reads timed: each one slower than a frame at 30 fps logged (the first 64), and a
/// summary every 4096 reads: to tell the card's reads from other causes when the game stutters.
static u32 aoc_reads, aoc_slow_logged;
static u64 aoc_read_bytes, aoc_read_ns, aoc_read_max_ns;
static void aocTimed(u64 offset, u64 size, u64 ns) {
    __atomic_fetch_add(&aoc_read_bytes, size, __ATOMIC_RELAXED);
    const u64 total = __atomic_add_fetch(&aoc_read_ns, ns, __ATOMIC_RELAXED);
    u64 max = __atomic_load_n(&aoc_read_max_ns, __ATOMIC_RELAXED);
    while (ns > max && !__atomic_compare_exchange_n(&aoc_read_max_ns, &max, ns, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    if (ns > 33333333ull && __atomic_fetch_add(&aoc_slow_logged, 1, __ATOMIC_RELAXED) < 64)
        logLineHex4("add-on content: a slow read (offset size microseconds): ", offset, size, ns / 1000, 0);
    const u32 n = __atomic_add_fetch(&aoc_reads, 1, __ATOMIC_RELAXED);
    if (!(n % 4096))
        logLineHex4("add-on content: reads so far (count bytes average-us slowest-us): ", n,
                    __atomic_load_n(&aoc_read_bytes, __ATOMIC_RELAXED), total / n / 1000,
                    __atomic_load_n(&aoc_read_max_ns, __ATOMIC_RELAXED) / 1000);
}
/// A request to one of the module's storages (IStorage): answered into `raw`; its result.
static u32 aocStorage(u32 slot, u32 cmd, const u8* args, const u8* args_end, HipcParsedRequest* req, u8* raw, u32* raw_size) {
    *raw_size = 0;
    if (cmd == 0) {  // Read(offset, size) into the buffer
        u64 room = 0;
        u8* buf = outBuffer(req, &room);
        const u64 offset = args + 16 <= args_end ? rd64(args) : 0, size = args + 16 <= args_end ? rd64(args + 8) : 0;
        if (args + 16 <= args_end && !size) return 0;  // nothing to read (X-2 asks so, with an empty buffer): done
        if (args + 16 > args_end || !buf || size > room) {
            logLineHex4("add-on content: a read without its buffer (offset size room buffers): ", offset, size, room,
                        (u64)req->meta.num_recv_buffers << 32 | req->meta.num_recv_statics);
            return 0x2EE202;
        }
        if (!logging()) return aocRead(slot, offset, buf, size);
        const u64 start = armGetSystemTick();
        const u32 result = aocRead(slot, offset, buf, size);
        aocTimed(offset, size, armTicksToNs(armGetSystemTick() - start));
        return result;
    }
    if (cmd == 4) {  // GetSize
        const u64 size = aoc_store[slot].size;
        for (u32 k = 0; k < 8; k++) raw[k] = (u8)(size >> (8 * k));
        *raw_size = 8;
        return 0;
    }
    if (cmd == 1 || cmd == 3) return 0x313802;  // Write, SetSize: the data can't be written (fs: unsupported operation)
    for (u32 k = 0; k < 0x40; k++) raw[k] = 0;  // Flush, OperateRange: done, nothing to say
    *raw_size = cmd == 5 ? 0x40 : 0;
    return 0;
}
/// The add-on content service's commands answered here (the root object's): count, list, base id, preparation, and the three
/// mount notices. 1 when answered (`raw`: what it gives back), 0 when the service's own.
static int aocService(u32 cmd, const u8* args, const u8* args_end, HipcParsedRequest* req, u8* raw, u32* raw_size) {
    *raw_size = 0;
    const u32 count = aocCount();
    if (cmd == 2) {  // CountAddOnContent
        put32(raw, count), *raw_size = 4;
        logLineHex("add-on content: the service's count answered from the card: ", count);
        return 1;
    }
    if (cmd == 3) {  // ListAddOnContent(offset, count): the indexes, into the buffer
        u64 room = 0;
        u8* buf = outBuffer(req, &room);
        if (args + 8 > args_end || !buf) return 0;
        const u32 from = rd32(args), want = rd32(args + 4);
        u32 n = 0;
        for (u32 k = from; k < count && n < want && n < room / 4; k++, n++) put32(buf + 4 * n, standinAoc.index[k]);
        put32(raw, n), *raw_size = 4;
        logLineHex("add-on content: the service's list answered from the card: ", n);
        return 1;
    }
    if (cmd == 5) {  // GetAddOnContentBaseId
        const u64 base = standinAoc.application + 0x1000;
        for (u32 k = 0; k < 8; k++) raw[k] = (u8)(base >> (8 * k));
        *raw_size = 8;
        return 1;
    }
    return cmd == 6 || cmd == 7 || cmd == 11 || cmd == 12 || cmd == 50;  // Prepare..., NotifyMount/Unmount, CheckMountStatus
}
/// A request the SDK sends, looked at for the add-on content: to the service, to a storage of the module's, or asking the file
/// system for one. 1: answered here (*out is what the system call returns); 0: not the module's.
__attribute__((noinline)) static int aocTry(u8* m, u64 size, u32 h, int user_buffer, u32* out) {
    if (!aocOn()) return 0;
    const u32 type = rd32(m) & 0xFFFF;
    const u64 limit = user_buffer ? size : 0x100;
    if (AOC_HANDLE(h)) {  // a storage of the module's, as a session of its own
        const u32 slot = h & 0xFFFF;
        if (type == 2 || slot >= AOC_STORAGES || !aoc_store[slot].used) {
            *out = 0xF601;
            return 1;
        }
        HipcParsedRequest req = hipcParseRequest(m);
        u8* d = saveData(m, &req);
        if (type == 5 || type == 7) {  // control: the pointer buffer's size is the card's; nothing else is offered
            const u32 cmd = d + 16 <= m + limit && rd32(d) == SFCI ? rd32(d + 8) : ~0u;
            if (cmd == 3) {
                *out = saveSend(m, size, card_sd, user_buffer);
                return 1;
            }
            saveAnswerPlain(m, SAVE_NONE, 0);
            *out = 0;
            return 1;
        }
        const u8* end = (const u8*)req.data.data_words + 4 * req.meta.num_data_words;
        if (end > m + limit || d + 16 > end || rd32(d) != SFCI) {
            saveAnswerPlain(m, SAVE_NONE, 0);
            *out = 0;
            return 1;
        }
        u8 raw[0x40];
        u32 raw_size = 0;
        const u32 result = aocStorage(slot, rd32(d + 8), d + 16, end, &req, raw, &raw_size);
        saveAnswerPlainData(m, result, raw, raw_size);
        *out = 0;
        return 1;
    }
    if (type != 4 && type != 6 && type != 5 && type != 7) return 0;
    HipcParsedRequest req = hipcParseRequest(m);
    u8* d = saveData(m, &req);
    const u8* end = (const u8*)req.data.data_words + 4 * req.meta.num_data_words;
    if (end > m + limit || d + 16 > end) return 0;
    if (h == aoc_session && (type == 5 || type == 7)) {  // the service's session made a domain: its root object kept
        const int convert = rd32(d) == SFCI && rd32(d + 8) == 0;
        *out = saveSend(m, size, h, user_buffer);
        const u8* answer = payload(m, "SFCO");
        if (!*out && convert && answer && !rd32(answer + 8)) {
            aoc_root = rd32(answer + 16);
            logLineHex("add-on content: its session made a domain, its object: ", aoc_root);
        }
        return 1;
    }
    if (type != 4 && type != 6) return 0;
    u8 raw[0x40];
    u32 raw_size = 0;
    if (rd32(d) == SFCI) {  // no domain
        const u32 cmd = rd32(d + 8);
        if (h == aoc_session && !aoc_root) {
            if (!aocService(cmd, d + 16, end, &req, raw, &raw_size)) {
                logLineHex("add-on content: a command of the service left to it: ", cmd);
                return 0;
            }
            saveAnswerPlainData(m, 0, raw, raw_size);
            *out = 0;
            return 1;
        }
        if (cmd != 202 || d + 16 + 16 > end) return 0;
        const int which = aocWhich(rd64(d + 16 + 8));
        if (which < 0) return 0;
        const int slot = aocOpen((u32)which);
        logLineHex(slot < 0 ? "add-on content: its data couldn't be opened on the card, index " : "add-on content: its data given from the card, index ",
                   standinAoc.index[which]);
        if (slot < 0) saveAnswerPlain(m, SAVE_NONE, 0);
        else saveAnswerPlain(m, 0, 0x60000000u | (u32)slot);
        *out = 0;
        return 1;
    }
    if (d[0] == 2 && AOC_OBJECT(rd32(d + 4))) {  // a storage of the module's closed
        aocClose(rd32(d + 4) & 0xFFFF);
        zero(m, 0x100);
        *out = 0;
        return 1;
    }
    if (d[0] != 1 || d + 32 > end || rd32(d + 16) != SFCI) return 0;
    const u32 object = rd32(d + 4), cmd = rd32(d + 24);
    if (AOC_OBJECT(object)) {
        const u32 slot = object & 0xFFFF;
        if (slot >= AOC_STORAGES || !aoc_store[slot].used) saveAnswerDomain(m, SAVE_NONE, 0, 0, 0);
        else {
            const u32 result = aocStorage(slot, cmd, d + 32, end, &req, raw, &raw_size);
            saveAnswerDomain(m, result, raw, raw_size, 0);
        }
        *out = 0;
        return 1;
    }
    if (h == aoc_session && aoc_root && object == aoc_root) {
        if (!aocService(cmd, d + 32, end, &req, raw, &raw_size)) {
            logLineHex("add-on content: a command of the service left to it: ", cmd);
            return 0;
        }
        saveAnswerDomain(m, 0, raw, raw_size, 0);
        *out = 0;
        return 1;
    }
    if (cmd != 202 || d + 32 + 16 > end) return 0;
    const int which = aocWhich(rd64(d + 32 + 8));
    if (which < 0) return 0;
    const int slot = aocOpen((u32)which);
    logLineHex(slot < 0 ? "add-on content: its data couldn't be opened on the card, index " : "add-on content: its data given from the card, index ",
               standinAoc.index[which]);
    if (slot < 0) saveAnswerDomain(m, SAVE_NONE, 0, 0, 0);
    else saveAnswerDomain(m, 0, 0, 0, 0x4E410000u | (u32)slot);
    *out = 0;
    return 1;
}

// ---- a log of the game's requests (N Launcher addition) --------------------
// With a path written here by the tool that installs the module (standinLog.path, an SD path), the module writes one line
// for each request the game sends that comes back with an error, and for each request to open, create or extend save
// data, temporary or cache storage (whatever its result): which session (the service's name when SM gave it), the
// command and the result, and for the save and storage requests their first bytes. For telling which storage or service
// a game run in another title's place doesn't get. The line is written before the game sees the answer (a game that
// ends itself on the error has it on the card), on the card's file system through HEN. The thread's message buffer,
// which holds the game's answer, is kept and given back around the write. At most LOG_MAX_LINES lines. No user is
// named: a user's id seen in a save request is blanked wherever it is in the bytes logged ("user=hidden"), and the
// bytes of other requests aren't logged at all.
__attribute__((used, visibility("hidden"))) volatile struct {
    char magic[16];
    char path[0x200];
} standinLog = {"NX2STANDIN-LOG1", {0}};

#define LOG_MAX_LINES 3000
#define LOG_NAMES 96
static Service log_file;
static s64 log_at;
static u32 log_lines;
static int log_on;
static int logging(void) { return log_on; }
static u8 log_lock;
static char log_text[640];
static struct {
    u32 handle;
    char name[10];
} log_names[LOG_NAMES];
static u32 log_name_count;
#define LOG_USERS 8
static u8 log_users[LOG_USERS][16];  // the users' ids seen in save requests, to be blanked in the log
static u32 log_user_count;

typedef struct {
    u32 type, cmd, object, args_size;
    int sm, domain, hidden;
    char name[9];
    u8 args[0x48];
} LogPre;

static void logTake(void) {
    for (u32 tries = 0; __atomic_test_and_set(&log_lock, __ATOMIC_ACQUIRE); tries++) svcSleepThread(tries < 4 ? 0 : 100000);
}
static void logGive(void) { __atomic_clear(&log_lock, __ATOMIC_RELEASE); }
static u32 logPut(u32 at, const char* s) {
    for (; *s && at < sizeof log_text - 2; s++) log_text[at++] = *s;
    return at;
}
static u32 logHex(u32 at, u64 v, int digits) {
    for (int k = digits - 1; k >= 0 && at < sizeof log_text - 2; k--) log_text[at++] = "0123456789abcdef"[(v >> (4 * k)) & 15];
    return at;
}
static u32 logDec(u32 at, u64 v) {
    char d[24];
    int n = 0;
    do d[n++] = (char)('0' + v % 10), v /= 10;
    while (v && n < 24);
    while (n && at < sizeof log_text - 2) log_text[at++] = d[--n];
    return at;
}
/// The line in log_text written at the file's end. Under log_lock.
static void logWrite(u32 len) {
    u8 keep[0x100];
    u8* t = tls();
    for (u32 k = 0; k < 0x100; k++) keep[k] = t[k];
    const struct {
        u32 option;
        u32 pad;
        s64 offset;
        u64 size;
    } write = {FsWriteOption_Flush, 0, log_at, len};
    if (R_SUCCEEDED(serviceDispatchIn(&log_file, 1, write,
                                      .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In | SfBufferAttr_HipcMapTransferAllowsNonSecure},
                                      .buffers = {{log_text, len}})))
        log_at += len;
    for (u32 k = 0; k < 0x100; k++) t[k] = keep[k];
}
static void logLine(const char* text) {
    if (!log_on) return;
    logTake();
    u32 at = logPut(0, text);
    log_text[at++] = '\n';
    logWrite(at);
    logGive();
}
/// The file made anew on the card's file system `sd`, kept open.
static void logOpen(Handle sd) {
    static char path[0x301];
    u32 n = 0;
    for (; standinLog.path[n] && n < sizeof standinLog.path - 1 && n < sizeof path - 1; n++) path[n] = standinLog.path[n];
    for (u32 k = n; k < sizeof path; k++) path[k] = 0;
    Service fs;
    serviceCreate(&fs, sd);
    const struct {
        u32 option;
        u64 size;
    } make = {0, 0};
    serviceDispatch(&fs, 1, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In}, .buffers = {{path, sizeof path}});  // DeleteFile
    serviceDispatchIn(&fs, 0, make, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In}, .buffers = {{path, sizeof path}});  // CreateFile
    const u32 mode = FsOpenMode_Write | FsOpenMode_Append;
    if (R_FAILED(serviceDispatchIn(&fs, 8, mode, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                                   .buffers = {{path, sizeof path}}, .out_num_objects = 1, .out_objects = &log_file)))
        return;
    log_on = 1;
}
static const char* logName(u32 h) {
    for (u32 k = 0; k < log_name_count && k < LOG_NAMES; k++)
        if (log_names[k].handle == h) return log_names[k].name;
    return "?";
}
static void logNameSet(u32 h, const char* name, int child) {
    if (!h || log_name_count >= LOG_NAMES) return;
    const u32 at = log_name_count++;
    u32 n = 0;
    for (; name[n] && n < 8; n++) log_names[at].name[n] = name[n];
    if (child && n < 9) log_names[at].name[n++] = '*';
    log_names[at].name[n] = 0;
    log_names[at].handle = h;
}
/// What is needed of a request for its line, read before it is sent (the answer takes its place).
static void logPre(LogPre* p, const u8* m, u64 size) {
    p->type = rd32(m) & 0xFFFF;
    const u8* q = payload(m, "SFCI");
    p->cmd = q ? rd32(q + 8) : p->type >= 16 ? p->type - 16 : ~0u;
    p->domain = q && q - m >= 32 && q[-16] == 1;
    p->object = p->domain ? rd32(q - 12) : 0;
    p->sm = 0, p->name[0] = 0, p->args_size = 0;
    if (!q && p->type == 17) {
        p->sm = 1;
        for (u32 k = 0; k < 8; k++) p->name[k] = (char)m[8 + k];
    } else if (q && (p->type == 4 || p->type == 6) && p->cmd == 1 && q + 24 <= m + 0x100 && q[16] > 0x20 && q[16] < 0x7F) {
        // (a CMIF GetServiceHandle names its service; another service's command 1 isn't one)
        p->sm = 1;
        for (u32 k = 0; k < 8; k++) p->name[k] = (char)q[16 + k];
    }
    p->name[8] = 0;
    p->hidden = 0;
    if (q) {
        const u64 limit = size < 0x100 ? size : 0x100;
        const u64 from = (u64)(q + 16 - m);
        u64 n = from < limit ? limit - from : 0;
        if (n > sizeof p->args) n = sizeof p->args;
        for (u64 k = 0; k < n; k++) p->args[k] = q[16 + k];
        p->args_size = (u32)n;
    }
    // (the user's id: where a save request has it, kept to be found again; then blanked wherever a known one is)
    const u8* user = 0;
    if ((p->cmd == 51 || p->cmd == 52 || p->cmd == 53 || p->cmd == 28) && p->args_size >= 32) user = p->args + 16;
    else if ((p->cmd == 22 || p->cmd == 23) && p->args_size > 0x20 && p->args[0x20] == 1) user = p->args + 8;
    logTake();
    int known = 1;  // (no id, or one all zero: nothing to keep)
    for (u32 k = 0; user && k < 16; k++)
        if (user[k]) known = 0;
    for (u32 u = 0; !known && u < log_user_count; u++) {
        u32 same = 1;
        for (u32 k = 0; k < 16 && same; k++) same = log_users[u][k] == user[k];
        known = same;
    }
    if (!known && log_user_count < LOG_USERS) {
        for (u32 k = 0; k < 16; k++) log_users[log_user_count][k] = user[k];
        log_user_count++;
    }
    for (u32 u = 0; u < log_user_count; u++)
        for (u32 at = 0; at + 16 <= p->args_size; at++) {
            u32 same = 1;
            for (u32 k = 0; k < 16 && same; k++) same = p->args[at + k] == log_users[u][k];
            if (!same) continue;
            for (u32 k = 0; k < 16; k++) p->args[at + k] = 0;
            p->hidden = 1;
        }
    logGive();
}
/// The commands logged whatever their result: fsp-srv's to create, open and extend save data (temporary and cache
/// storage are save data too), and the applet's about saves and cache storage (25 to 29: extend, size, create, size max,
/// cache storage max).
static int logAlways(u32 cmd) {
    return cmd == 22 || cmd == 23 || cmd == 24 || cmd == 25 || cmd == 26 || cmd == 27 || cmd == 28 || cmd == 29 ||
           cmd == 51 || cmd == 52 || cmd == 53 || cmd == 60 || cmd == 61 || cmd == 62 || cmd == 66 || cmd == 67 || cmd == 68;
}
/// After the request: its line, when its result is an error or its command is one of logAlways's; the handle SM gave
/// named after its service, and a session handed back by a named one after it.
static void logPost(const LogPre* p, u32 h, u32 kernel_rc, const u8* m) {
    if (!log_on) return;
    const u8* a = payload(m, "SFCO");
    const u32 result = kernel_rc ? kernel_rc : a ? rd32(a + 8) : p->type >= 16 ? shortResult(m) : 0;
    const u32 w1 = rd32(m + 4);
    u32 handed = 0;
    if (!kernel_rc && (w1 >> 31)) {
        const u32 d = rd32(m + 8);
        const u32 at = 12 + ((d & 1) ? 8 : 0) + 4 * (d >> 1 & 15);  // (the copied handles first, then the moved ones)
        if ((d >> 5 & 15) && at + 4 <= 0x100) handed = rd32(m + at);
    }
    logTake();
    if (!result && handed) {
        if (p->sm) logNameSet(handed, p->name, 0);
        else if (logName(h)[0] != '?') logNameSet(handed, logName(h), 1);
    }
    if ((!result && (p->sm || !logAlways(p->cmd))) || log_lines >= LOG_MAX_LINES || p->cmd == ~0u) {
        logGive();
        return;
    }
    log_lines++;
    u32 at = logDec(0, armTicksToNs(armGetSystemTick()) / 1000000);
    at = logPut(at, " ms h=");
    at = logHex(at, h, 8);
    at = logPut(at, " ");
    at = logPut(at, p->sm ? "sm" : logName(h));
    if (p->sm) at = logPut(at, " ask="), at = logPut(at, p->name);
    at = logPut(at, " cmd=");
    at = logDec(at, p->cmd);
    if (p->domain) at = logPut(at, " obj="), at = logHex(at, p->object, 8);
    at = logPut(at, " rc=");
    at = logHex(at, result, 8);
    if (handed) at = logPut(at, " gave="), at = logHex(at, handed, 8);
    if (p->hidden) at = logPut(at, " user=hidden");
    u32 used = logAlways(p->cmd) ? p->args_size : 0;  // (another request's bytes may name a user: not logged)
    while (used && !p->args[used - 1]) used--;
    if (used) {
        at = logPut(at, " args=");
        for (u32 k = 0; k < used; k++) at = logHex(at, p->args[k], 2);
    }
    log_text[at++] = '\n';
    logWrite(at);
    logGive();
}

#if defined(STANDIN_DIAG) && (STANDIN_DIAG == 7 || STANDIN_DIAG == 8 || STANDIN_DIAG == 9)
// (builds 7 to 9: build 6 without hooks.s. Its entries and trampolines are these, never run)
void standinEntry16(void) {}
void standinEntry12(void) {}
void standinEntry17(void) {}
void standinEntry18(void) {}
void standinEntry21(void) {}
void standinEntry22(void) {}
u32 standinTrampolines[64 * 4];
#if STANDIN_DIAG == 8
// (build 8: build 7 with its code made longer than a page, by instructions that do nothing and are never run)
__asm__(".section .text.pad8, \"ax\"\n"
        ".global standinPad8\n"
        ".hidden standinPad8\n"
        "standinPad8:\n"
        ".fill 1200, 4, 0xd503201f\n"
        ".previous\n");
extern const u32 standinPad8[];
#endif
#if STANDIN_DIAG == 9
// (build 9: build 7 with a few brk instructions in its code, never run, as the trampolines are before they are written)
__asm__(".section .text.pad9, \"ax\"\n"
        ".global standinPad9\n"
        ".hidden standinPad9\n"
        "standinPad9:\n"
        ".fill 16, 4, 0xd4200000\n"
        ".previous\n");
extern const u32 standinPad9[];
#endif
#endif
/// A patched system call: r holds x0-x7 in, and x0-x7 out.
__attribute__((visibility("hidden"))) void standinSvc(u64* r, u32 n) {
#if defined(STANDIN_DIAG) && (STANDIN_DIAG == 2 || STANDIN_DIAG >= 4)
    // (a test build: the calls are patched, and every one goes to the kernel as it came)
    switch (n) {
    case 0x21: r[0] = svcSendSyncRequest((Handle)r[0]); return;
    case 0x22: r[0] = svcSendSyncRequestWithUserBuffer((void*)r[0], r[1], (Handle)r[2]); return;
    case 0x16: r[0] = svcCloseHandle((Handle)r[0]); return;
    case 0x12: r[0] = svcClearEvent((Handle)r[0]); return;
    case 0x17: r[0] = svcResetSignal((Handle)r[0]); return;
    case 0x18: {
        s32 index = -1;
        r[0] = svcWaitSynchronization(&index, (const Handle*)r[1], (s32)r[2], r[3]);
        r[1] = (u64)(s64)index;
        return;
    }
    }
    return;
#endif
    switch (n) {
    case 0x21: {
        const u32 h = (u32)r[0];
        u32 saved = 0;
        LogPre pre;
        const int logging = log_on && !STOOD_HANDLE(h);
        if (logging) logPre(&pre, tls(), 0x100);
        if (STOOD_HANDLE(h)) r[0] = standinAnswer(tls(), h);
        else if (savesTry(tls(), 0x100, h, 0, &saved)) r[0] = saved;
        else if (aocTry(tls(), 0x100, h, 0, &saved)) r[0] = saved;
        else if (cacheCreateTry(tls(), 0x100, 0, &saved)) r[0] = saved;
        else r[0] = sendReal(tls(), 0x100, h, 0);
        if (logging) logPost(&pre, h, (u32)r[0], tls());
        return;
    }
    case 0x22: {
        const u32 h = (u32)r[2];
        u8* m = (u8*)r[0];
        u32 saved = 0;
        LogPre pre;
        const int logging = log_on && !STOOD_HANDLE(h) && r[1] >= 0x100;
        if (logging) logPre(&pre, m, r[1]);
        if (STOOD_HANDLE(h)) r[0] = standinAnswer(m, h);
        else if (r[1] >= 0x100 && savesTry(m, r[1], h, 1, &saved)) r[0] = saved;
        else if (r[1] >= 0x100 && aocTry(m, r[1], h, 1, &saved)) r[0] = saved;
        else if (r[1] >= 0x100 && cacheCreateTry(m, r[1], 1, &saved)) r[0] = saved;
        else r[0] = sendReal(m, r[1], h, 1);
        if (logging) logPost(&pre, h, (u32)r[0], m);
        return;
    }
    case 0x16:
        if (SAVE_HANDLE(r[0])) {  // the save's file system closed: its place free again
            const u32 at = (u32)r[0] & 0xFFFF;
            if (at < SAVE_SLOTS) {
                saveTake();
                if (save_slots[at].kind == SaveFs) save_slots[at].kind = SaveFree;
                saveGive();
            }
            r[0] = 0;
            return;
        }
        if (AOC_HANDLE(r[0])) {  // a storage of the module's closed (add-on content)
            aocClose((u32)r[0] & 0xFFFF);
            r[0] = 0;
            return;
        }
        r[0] = STOOD_HANDLE(r[0]) ? 0 : svcCloseHandle((Handle)r[0]);
        return;
    case 0x12:
        r[0] = STOOD_HANDLE(r[0]) ? 0 : svcClearEvent((Handle)r[0]);
        return;
    case 0x17:
        r[0] = STOOD_HANDLE(r[0]) ? 0 : svcResetSignal((Handle)r[0]);
        return;
    case 0x18: {  // in: x1 handles, w2 count, x3 timeout; out: w0 result, w1 index
        const u32* all = (const u32*)r[1];
        const s32 count = (s32)r[2];
        u32 real[64], place[64], used = 0, mine = 0;
        if (all && count > 0 && count <= 64) {
            for (s32 k = 0; k < count; k++) {
                if (STOOD_HANDLE(all[k])) mine++;
                else real[used] = all[k], place[used++] = (u32)k;
            }
        }
        s32 index = -1;
        if (!mine) {
            r[0] = svcWaitSynchronization(&index, (const Handle*)all, count, r[3]);
            r[1] = (u64)(s64)index;
            return;
        }
        // The module's handles never signal: the wait goes on for the
        // kernel's alone (with none, until its time is up).
        const u32 rc = svcWaitSynchronization(&index, (const Handle*)real, (s32)used, r[3]);
        r[0] = rc;
        r[1] = !rc && index >= 0 && (u32)index < used ? place[index] : (u64)(s64)index;
        return;
    }
    }
}

// ---- installing -----------------------------------------------------------

static u32 svcWord(u32 n) { return 0xD4000001u | n << 5; }
static int branchFits(u64 from, u64 to) {
    const s64 offset = (s64)(to - from);
    return offset >= -0x8000000LL && offset < 0x8000000LL && !(offset & 3);
}
static u32 branch(u64 from, u64 to, int link) {
    return (link ? 0x94000000u : 0x14000000u) | ((u32)((s64)(to - from) >> 2) & 0x3FFFFFFu);
}

/// A session of a service, through the SDK's SM client (a game's module has no SM session of its own).
static Result smOpen(Service* out, const char* name, size_t length) {
    if (!nnSmInitialize || !nnSmFinalize || !nnSmGetServiceHandle)
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    Result rc = nnSmInitialize();
    if (R_FAILED(rc)) return rc;
    Handle session = INVALID_HANDLE;
    rc = nnSmGetServiceHandle(&session, name, length);
    nnSmFinalize();
    if (R_SUCCEEDED(rc)) serviceCreate(out, session);
    return rc;
}
static Result openRo(Service* ro) {
    static const char Name[] = "ldr:ro";
    return smOpen(ro, Name, sizeof(Name) - 1);
}

static struct {
    KaihenCodeWrite writes[MAX_SITES];
    u32 tramp_payload[2 * 4 * MAX_SITES];
    u32 site_payload[2 * MAX_SITES];
    u64 sites[MAX_SITES];
    u32 numbers[MAX_SITES];
} work;

#ifdef STANDIN_DIAG
static u32 diag_found, diag_rc_ro = 0xFFFFFFFF, diag_rc_attach = 0xFFFFFFFF, diag_rc_tramp = 0xFFFFFFFF, diag_rc_sites = 0xFFFFFFFF;
static u64 diag_site, diag_tramp;
#endif
/// 1 when the SDK's calls were patched (both writes done); 0 when the game is left as it is.
static int install(void) {
    // The SDK's code: the region that holds its SM client.
    MemoryInfo info = {0};
    u32 page = 0;
    if (!nnSmGetServiceHandle ||
        R_FAILED(svcQueryMemory(&info, &page, (u64)(uintptr_t)nnSmGetServiceHandle)) ||
        info.perm != Perm_Rx || !info.size)
        return 0;
    static const u32 numbers[] = {0x21, 0x22, 0x16, 0x12, 0x17, 0x18};
    void (*const entries[])(void) = {standinEntry21, standinEntry22, standinEntry16,
                                     standinEntry12, standinEntry17, standinEntry18};
    const u32* code = (const u32*)(uintptr_t)info.addr;
    const u64 words = info.size / 4;
    u32 found = 0;
    for (u64 k = 0; k < words; k++) {
        const u32 word = code[k];
        if ((word & 0xFFE0001Fu) != 0xD4000001u) continue;
        const u32 n = (word >> 5) & 0xFFFF;
        u32 which = 0;
        while (which < 6 && numbers[which] != n) which++;
        if (which == 6) continue;
        if (found == MAX_SITES) return 0;  // more than expected: leave the game as it is
        work.sites[found] = info.addr + k * 4;
        work.numbers[found++] = which;
    }
    if (!found) return 0;

    const u64 tramp = (u64)(uintptr_t)standinTrampolines;
    for (u32 k = 0; k < found; k++) {
        const u64 t = tramp + 16 * k;
        const u64 entry = (u64)(uintptr_t)entries[work.numbers[k]];
        if (!branchFits(work.sites[k], t) || !branchFits(t + 12, work.sites[k] + 4) ||
            !branchFits(t + 4, entry))
            return 0;
    }

    Service ro;
#ifdef STANDIN_DIAG
    diag_found = found, diag_site = work.sites[0], diag_tramp = tramp;
    diag_rc_ro = openRo(&ro);
    if (R_FAILED(diag_rc_ro)) return 0;
    diag_rc_attach = kaihenAttachProcess(&ro);
    if (R_FAILED(diag_rc_attach)) {
        serviceClose(&ro);
        return 0;
    }
#else
    if (R_FAILED(openRo(&ro))) return 0;
    if (R_FAILED(kaihenAttachProcess(&ro))) {
        serviceClose(&ro);
        return 0;
    }
#endif
    // The trampolines first, in one range: brk until now.
    u32* tp = work.tramp_payload;
    for (u32 k = 0; k < 4 * found; k++) *tp++ = 0xD4200000u;
    for (u32 k = 0; k < found; k++) {
        const u64 t = tramp + 16 * k;
        *tp++ = 0xA9BF7BFDu;  // stp x29, x30, [sp, #-16]!
        *tp++ = branch(t + 4, (u64)(uintptr_t)entries[work.numbers[k]], 1);
        *tp++ = 0xA8C17BFDu;  // ldp x29, x30, [sp], #16
        *tp++ = branch(t + 12, work.sites[k] + 4, 0);
    }
    work.writes[0] = (KaihenCodeWrite){tramp, 16 * found, KaihenCodeWriteFlag_CheckExpected};
    Result rc = kaihenWriteCode(&ro, work.writes, 1, work.tramp_payload, 2 * 16 * found, 0);
#ifdef STANDIN_DIAG
    diag_rc_tramp = rc;
    if (STANDIN_DIAG == 5) {  // (the trampolines alone: the SDK's code isn't written)
        serviceClose(&ro);
        return 0;
    }
#endif
    if (R_SUCCEEDED(rc)) {
        // Then each call: its own instruction expected, a branch to its
        // trampoline written.
        for (u32 k = 0; k < found; k++) {
            work.writes[k] = (KaihenCodeWrite){work.sites[k], 4, KaihenCodeWriteFlag_CheckExpected};
            work.site_payload[2 * k] = svcWord(numbers[work.numbers[k]]);
            work.site_payload[2 * k + 1] = branch(work.sites[k], tramp + 16 * k, 0);
        }
        rc = kaihenWriteCode(&ro, work.writes, found, work.site_payload, 8 * found, 0);
#ifdef STANDIN_DIAG
        diag_rc_sites = rc;
#endif
    }
    serviceClose(&ro);
    return R_SUCCEEDED(rc);
}

/// The SD card's file system, through RO and HEN, as a game's description has no SD permission. INVALID_HANDLE when it
/// isn't reached.
static Handle sdOpen(void) {
    Service ro = {0}, hen = {0}, root = {0}, sd = {0};
    if (R_FAILED(openRo(&ro))) return INVALID_HANDLE;
    if (R_FAILED(kaihenAttachProcess(&ro))) {
        serviceClose(&ro);
        return INVALID_HANDLE;
    }
    Result rc = kaihenOpenHomebrewSession(&ro, &hen);
    serviceClose(&ro);
    if (R_FAILED(rc)) return INVALID_HANDLE;
    Handle root_handle = INVALID_HANDLE;
    rc = henGetFilesystemRoot(&hen, &root_handle);
    serviceClose(&hen);
    if (R_FAILED(rc)) return INVALID_HANDLE;
    serviceCreate(&root, root_handle);
    rc = serviceDispatch(&root, 18, .out_num_objects = 1, .out_objects = &sd);  // OpenSdCardFileSystem
    serviceClose(&root);
    return R_SUCCEEDED(rc) ? sd.session : INVALID_HANDLE;
}

// ---- the startup logo (N Launcher addition) ---------------------------------
// The system shows a title's startup logo until the program says it runs (IApplicationFunctions NotifyRunning) when the
// title's control data says its program ends the logo itself (LogoHandling Manual), and takes it away by itself otherwise
// (Auto). A game run in a title's place has the title's control data: a game whose own is Auto, run in place of a Manual
// title, never says it (its SDK's nn::oe::FinishStartupLogo, which sends it, is called only by a game that handles the logo
// itself), and the logo stays over it. With standinLogo.mode written 1 by the tool that installs the module (the title's
// control data is Manual), the module calls FinishStartupLogo for the game when none of the game's modules calls it, before
// the game's main (the game then shows black, not the logo, until it draws). The SDK's applet session is the only one: the
// applet manager gives a program one appletOE session (a second is "out of sessions", 0x615), and the SDK opens it before the
// module starts. That refusal is what tells the SDK's applet is up; when appletOE can still be opened, the SDK hasn't opened
// its own yet, FinishStartupLogo would find no applet, and the logo is left (the session is given back at once).
__attribute__((used, visibility("hidden"))) volatile struct {
    char magic[16];
    u32 mode;  // 0: left to the game and the system; 1: the title's program ends its logo itself
    u32 reserved;
} standinLogo = {"NX2STANDIN-LGO1", 0, 0};

enum { MemTypeCodeStatic = 3 };
/// Whether [at, at + size) is mapped and readable.
static int readable(u64 at, u64 size) {
    MemoryInfo info = {0};
    u32 page = 0;
    return R_SUCCEEDED(svcQueryMemory(&info, &page, at)) && (info.perm & Perm_R) && at >= info.addr &&
           at + size >= at && at + size <= info.addr + info.size;
}
/// Whether the module whose code starts at `base` names `name` among its dynamic symbols' names: its MOD0 (at the offset
/// its second word gives), its dynamic section, and that section's string table, each checked to be mapped first.
static int moduleNames(u64 base, const char* name, u32 length) {
    if (!readable(base, 8)) return 0;
    const u64 mod0 = base + rd32((const volatile u8*)(uintptr_t)(base + 4));
    if (!readable(mod0, 8) || rd32((const volatile u8*)(uintptr_t)mod0) != 0x30444F4D) return 0;  // "MOD0"
    const u64 dynamic = mod0 + (u64)(s64)(s32)rd32((const volatile u8*)(uintptr_t)(mod0 + 4));
    u64 strtab = 0, strsz = 0;
    for (u32 k = 0; k < 256 && readable(dynamic + 16 * k, 16); k++) {
        const u64 tag = rd64((const u8*)(uintptr_t)(dynamic + 16 * k)), value = rd64((const u8*)(uintptr_t)(dynamic + 16 * k + 8));
        if (tag == 0) break;
        if (tag == 5) strtab = base + value;  // DT_STRTAB (module-relative, as rtld reads it)
        if (tag == 10) strsz = value;         // DT_STRSZ
    }
    if (!strtab || strsz < length + 2 || strsz > (64u << 20) || !readable(strtab, strsz)) return 0;
    const char* s = (const char*)(uintptr_t)strtab;
    for (u64 at = 1; at + length < strsz; at++) {  // (a whole name: a zero before and after it)
        if (s[at - 1] || s[at + length]) continue;
        u32 k = 0;
        while (k < length && s[at + k] == name[k]) k++;
        if (k == length) return 1;
    }
    return 0;
}
/// Whether a module of the game calls nn::oe::FinishStartupLogo: neither the SDK's (which has the function) nor this one
/// (which imports it, to call it for the game).
static int gameEndsLogo(void) {
    static const char name[] = "_ZN2nn2oe17FinishStartupLogoEv";
    MemoryInfo info = {0};
    u32 page = 0;
    u64 sdk = 0, self = 0;
    if (nnSmGetServiceHandle && R_SUCCEEDED(svcQueryMemory(&info, &page, (u64)(uintptr_t)nnSmGetServiceHandle))) sdk = info.addr;
    if (R_SUCCEEDED(svcQueryMemory(&info, &page, (u64)(uintptr_t)gameEndsLogo))) self = info.addr;
    u64 at = 0;
    for (u32 regions = 0; regions < 4096; regions++) {
        if (R_FAILED(svcQueryMemory(&info, &page, at))) break;
        if (info.type == MemTypeCodeStatic && info.perm == Perm_Rx && info.addr != sdk && info.addr != self &&
            moduleNames(info.addr, name, sizeof name - 1))
            return 1;
        const u64 next = info.addr + info.size;
        if (next <= at) break;
        at = next;
    }
    return 0;
}
static void logLineHex(const char* text, u32 value) {
    if (!log_on) return;
    logTake();
    u32 at = logPut(0, text);
    at = logHex(at, value, 8);
    log_text[at++] = '\n';
    logWrite(at);
    logGive();
}
/// A line with four 64-bit values (hex, spaced).
static void logLineHex4(const char* text, u64 a, u64 b, u64 c, u64 d) {
    if (!log_on) return;
    logTake();
    u32 at = logPut(0, text);
    const u64 v[4] = {a, b, c, d};
    for (u32 k = 0; k < 4; k++) {
        at = logHex(at, (u32)(v[k] >> 32), 8), at = logHex(at, (u32)v[k], 8);
        log_text[at++] = k < 3 ? ' ' : '\n';
    }
    logWrite(at);
    logGive();
}
/// The logo ended for the game when the title's program ends it (standinLogo.mode 1) and the game doesn't: the SDK's
/// FinishStartupLogo, once the SDK's applet is up (appletOE taken).
#define SM_OUT_OF_SESSIONS 0x615u
static void logoEnd(void) {
    if (standinLogo.mode != 1) return;
    if (gameEndsLogo()) {
        logLine("startup logo: the game ends it itself (FinishStartupLogo): left to it");
        return;
    }
    if (!nnOeFinishStartupLogo) {
        logLine("startup logo: the game's SDK has no FinishStartupLogo: left");
        return;
    }
    static const char name[] = "appletOE";
    Service oe = {0};
    const Result rc = smOpen(&oe, name, sizeof name - 1);
    if (rc != SM_OUT_OF_SESSIONS) {
        if (R_SUCCEEDED(rc)) serviceClose(&oe);
        logLineHex("startup logo: the SDK's applet isn't up yet (appletOE: ", rc);
        return;
    }
    nnOeFinishStartupLogo();
    logLine("startup logo: the title's program ends it, the game doesn't: ended for it (the SDK's FinishStartupLogo)");
}

/// The SD card opened, when the installing tool set the saves' folder (they are then served from it), the log's file or the
/// add-on content's folder.
static void savesOpen(void) {
    const int saves = standinSaves.dir[0] != 0, log = standinLog.path[0] != 0, aoc = aocCount() != 0;
    if (!saves && !log && !aoc) return;
    if (saves) save_state = 2;
    const Handle sd = sdOpen();
    if (sd == INVALID_HANDLE) return;
    card_sd = sd;
    if (log) logOpen(sd);
    if (!saves) return;
    save_sd = sd;
    save_state = 1;
    char dir[sizeof standinSaves.dir];
    for (u32 k = 0; k < sizeof dir; k++) dir[k] = standinSaves.dir[k];
    dir[sizeof dir - 1] = 0;
    saveMkdir(dir);
    // (the temporary storage: "lfs-temporary" in the saves' folder's parent, emptied now, before the game's main, as the
    // system empties a game's own at its start; the cache storage: "lfs-cache" there, kept. Neither is served when the
    // folder has no parent below the card's root)
    u32 end = 0, slash = 0;
    for (; dir[end]; end++)
        if (dir[end] == '/') slash = end;
    static const char temp[] = "/lfs-temporary", cache[] = "/lfs-cache";
    if (slash > 0 && slash + sizeof temp < sizeof save_temp) {
        for (u32 k = 0; k < slash; k++) save_temp[k] = save_cache[k] = dir[k];
        for (u32 k = 0; k < sizeof temp; k++) save_temp[slash + k] = temp[k];
        for (u32 k = 0; k < sizeof cache; k++) save_cache[slash + k] = cache[k];
        saveOnPath(4, save_temp);  // DeleteDirectoryRecursively (not there: nothing to empty)
    }
}

#if defined(STANDIN_SDPROBE) || (defined(STANDIN_DIAG) && (STANDIN_DIAG == 4 || STANDIN_DIAG == 5))
// ---- a test build: does a game's module reach the SD card through HEN? ------
// (make SDPROBE=1.) A game's description has no SD card permission, but RO
// gives a module a HEN session (kaihenOpenHomebrewSession on an attached
// ldr:ro session), and HEN a clone of its file system root, with full access
// (henGetFilesystemRoot). This asks for each in turn and opens the SD card
// with it (fsp-srv OpenSdCardFileSystem, 18). What each step answered is
// written to sdmc:/nx2/standin-sd-probe.txt, which is the proof it got
// there: saves and add-on content could then be served from the card
// (SAVES.md, ADDONS.md). When the card isn't reached nothing can be written,
// so the game's start is held 6 seconds times the number of the step that
// failed (1 ldr:ro, 2 attach, 3 HEN session, 4 file system root, 5 SD card,
// 6 the file), to be told by the clock. Nothing else is touched.
static char probe_text[4096];
static u32 probe_used;
static void probeSay(const char* s) {
    for (; *s && probe_used < sizeof probe_text - 1; s++) probe_text[probe_used++] = *s;
}
static void probeHex(const char* what, u32 v) {
    probeSay(what);
    probeSay("0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        const char digit[2] = {"0123456789abcdef"[(v >> shift) & 15], 0};
        probeSay(digit);
    }
    probeSay("\n");
}
__attribute__((unused)) static void sdProbe(void) {
    u32 step = 0;
    Service ro = {0}, hen = {0}, root = {0}, sd = {0}, file = {0};
    Result rc = openRo(&ro);
    probeSay("standin SD probe: a game's module reaching the SD card through HEN\n");
    probeHex("ldr:ro through the SDK's sm: ", rc);
    if (R_FAILED(rc)) goto held;
    step = 1;
    rc = kaihenAttachProcess(&ro);
    probeHex("ldr:ro AttachProcess: ", rc);
    if (R_FAILED(rc)) {
        serviceClose(&ro);
        goto held;
    }
    step = 2;
    rc = kaihenOpenHomebrewSession(&ro, &hen);
    probeHex("ldr:ro GetHomebrewSession (a HEN session): ", rc);
    serviceClose(&ro);
    if (R_FAILED(rc)) goto held;
    step = 3;
    Handle root_handle = INVALID_HANDLE;
    rc = henGetFilesystemRoot(&hen, &root_handle);
    probeHex("HEN GetFilesystemRoot: ", rc);
    serviceClose(&hen);
    if (R_FAILED(rc)) goto held;
    serviceCreate(&root, root_handle);
    step = 4;
    rc = serviceDispatch(&root, 18, .out_num_objects = 1, .out_objects = &sd);
    probeHex("fsp-srv OpenSdCardFileSystem: ", rc);
    serviceClose(&root);
    if (R_FAILED(rc)) goto held;
    step = 5;
    probeSay("the SD card is open from inside the game: saves and add-on content can be served from it\n");
    static char path[0x301] = "/nx2/standin-sd-probe.txt";
    const struct {
        u32 option;
        u64 size;
    } make = {0, 0};
    serviceDispatch(&sd, 1, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                    .buffers = {{path, sizeof path}});  // DeleteFile (an earlier report)
    serviceDispatchIn(&sd, 0, make, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                      .buffers = {{path, sizeof path}});  // CreateFile
    const u32 mode = FsOpenMode_Write | FsOpenMode_Append;
    rc = serviceDispatchIn(&sd, 8, mode, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                           .buffers = {{path, sizeof path}}, .out_num_objects = 1, .out_objects = &file);  // OpenFile
    if (R_SUCCEEDED(rc)) {
        const struct {
            u32 option;
            u32 pad;
            s64 offset;
            u64 size;
        } write = {FsWriteOption_Flush, 0, 0, probe_used};
        rc = serviceDispatchIn(&file, 1, write, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In | SfBufferAttr_HipcMapTransferAllowsNonSecure},
                               .buffers = {{probe_text, probe_used}});  // Write
        serviceClose(&file);
        if (R_SUCCEEDED(rc)) step = 6;
    }
    serviceClose(&sd);
held:
    if (step < 6) svcSleepThread(6000000000ull * (step + 1));
}
#endif
#if defined(STANDIN_DIAG) && (STANDIN_DIAG == 4 || STANDIN_DIAG == 5)
// (builds 4 and 5: what the memory at an address is, for the report: its block's start and size, permission, type and attribute)
static void diagMemory(const char* what, u64 at) {
    MemoryInfo info = {0};
    u32 page = 0;
    const Result rc = svcQueryMemory(&info, &page, at);
    probeSay(what);
    probeSay("\n");
    probeHex("  query: ", rc);
    probeHex("  at (high): ", (u32)(at >> 32));
    probeHex("  at (low): ", (u32)at);
    probeHex("  block (high): ", (u32)(info.addr >> 32));
    probeHex("  block (low): ", (u32)info.addr);
    probeHex("  size (high): ", (u32)(info.size >> 32));
    probeHex("  size (low): ", (u32)info.size);
    probeHex("  perm: ", info.perm);
    probeHex("  type: ", info.type);
    probeHex("  attr: ", info.attr);
}
// (the card opened before anything is patched, through RO and HEN, and kept: the reports are then written by the module's own
// system calls, whatever became of the SDK's)
static Service diag_sd;
static u32 diagOpenSd(void) {
    Service ro = {0}, hen = {0}, root = {0};
    Result rc = openRo(&ro);
    if (R_FAILED(rc)) return rc;
    rc = kaihenAttachProcess(&ro);
    if (R_SUCCEEDED(rc)) rc = kaihenOpenHomebrewSession(&ro, &hen);
    serviceClose(&ro);
    if (R_FAILED(rc)) return rc;
    Handle root_handle = INVALID_HANDLE;
    rc = henGetFilesystemRoot(&hen, &root_handle);
    serviceClose(&hen);
    if (R_FAILED(rc)) return rc;
    serviceCreate(&root, root_handle);
    rc = serviceDispatch(&root, 18, .out_num_objects = 1, .out_objects = &diag_sd);  // OpenSdCardFileSystem
    serviceClose(&root);
    return rc;
}
// what was said so far, written to a file of the card (made anew)
static void diagWrite(const char* name) {
    static char path[0x301];
    u32 k = 0;
    for (; name[k] && k < sizeof path - 1; k++) path[k] = name[k];
    for (u32 z = k; z < sizeof path; z++) path[z] = 0;
    Service file = {0};
    const struct {
        u32 option;
        u64 size;
    } make = {0, 0};
    serviceDispatch(&diag_sd, 1, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In}, .buffers = {{path, sizeof path}});
    serviceDispatchIn(&diag_sd, 0, make, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In}, .buffers = {{path, sizeof path}});
    const u32 mode = FsOpenMode_Write | FsOpenMode_Append;
    if (R_FAILED(serviceDispatchIn(&diag_sd, 8, mode, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                                   .buffers = {{path, sizeof path}}, .out_num_objects = 1, .out_objects = &file)))
        return;
    const struct {
        u32 option;
        u32 pad;
        s64 offset;
        u64 size;
    } write = {FsWriteOption_Flush, 0, 0, probe_used};
    serviceDispatchIn(&file, 1, write, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In | SfBufferAttr_HipcMapTransferAllowsNonSecure},
                      .buffers = {{probe_text, probe_used}});
    serviceClose(&file);
}
#endif

/// rtld runs this (DT_INIT) after it relocated the game's modules, before the
/// game's main.
__attribute__((visibility("hidden"))) void standinInit(void) {
#ifdef STANDIN_DIAG
    // (test builds, make DIAG=n. 1: the module is loaded and does nothing. 2: the SDK's calls are patched and each goes to the
    // kernel as it came; no service is stood in for and no saves are served. 3: RO is opened and the process attached, nothing
    // written. The saves' folder is never read by these: the tool is to swap the saves, with its option off)
    (void)standinAllowed.count, (void)standinSaves.title;  // (read, so that both stay in the file for the tool to find)
    // (a test build serves no saves: a game whose tool left them to the module is ended here, before it can save into the
    // title's own)
    if (standinSaves.dir[0]) svcExitProcess();
#if STANDIN_DIAG == 2
    install();
#elif STANDIN_DIAG == 4 || STANDIN_DIAG == 5
    // (4: as 2, with a report on the card of what the memory was before and after and what each write answered,
    // sdmc:/nx2/standin-sd-probe.txt. 5: the same with the trampolines written and the SDK's code left alone)
    const u64 sdk = (u64)(uintptr_t)nnSmGetServiceHandle;
    probeSay(STANDIN_DIAG == 5 ? "standin diag 5 (trampolines only)\n" : "standin diag 4 (patched, passed through)\n");
    const u32 sd_rc = diagOpenSd();
    if (sd_rc) {  // (no card, no report: held, so that it shows)
        svcSleepThread(8000000000ull);
        return;
    }
    diagMemory("before: the SDK's code", sdk);
    diagMemory("before: the trampolines", (u64)(uintptr_t)standinTrampolines);
    diagWrite("/nx2/standin-diag-1.txt");  // (before anything is written to the code)
    const int done = install();
    probeHex("install: ", (u32)done);
    probeHex("sites found: ", diag_found);
    probeHex("ldr:ro: ", diag_rc_ro);
    probeHex("attach: ", diag_rc_attach);
    probeHex("write, trampolines: ", diag_rc_tramp);
    probeHex("write, sites: ", diag_rc_sites);
    diagMemory("after: the SDK's code (the same address)", sdk);
    if (diag_site) {
        diagMemory("after: the first patched call", diag_site);
        probeHex("  its word now: ", rd32((const volatile u8*)(uintptr_t)diag_site));
    }
    diagMemory("after: the trampolines", diag_tramp ? diag_tramp : (u64)(uintptr_t)standinTrampolines);
    if (diag_tramp) {
        const volatile u8* t = (const volatile u8*)(uintptr_t)diag_tramp;
        probeHex("  its words now: ", rd32(t));
        probeHex("  ", rd32(t + 4));
        probeHex("  ", rd32(t + 8));
        probeHex("  ", rd32(t + 12));
    }
    diagWrite("/nx2/standin-diag-2.txt");  // (after the writes, before any patched call is made)
    // (then one of the SDK's patched calls, on purpose: sm asked for a session)
    probeSay("a patched call is made now (the SDK's sm)\n");
    diagWrite("/nx2/standin-diag-3.txt");
    Handle again = INVALID_HANDLE;
    Result call = nnSmInitialize();
    probeHex("sm Initialize: ", call);
    if (R_SUCCEEDED(call)) {
        static const char Name[] = "ldr:ro";
        call = nnSmGetServiceHandle(&again, Name, sizeof(Name) - 1);
        probeHex("sm GetServiceHandle: ", call);
        nnSmFinalize();
        if (R_SUCCEEDED(call)) svcCloseHandle(again);
    }
    probeSay("the patched calls came back\n");
    diagWrite("/nx2/standin-diag-4.txt");
#elif STANDIN_DIAG >= 6 && STANDIN_DIAG <= 9
    // (6: all of build 2's code and data in the file, and at run time only what build 3 does: whether a game that closes with
    // build 2 closes for what the module holds, as it is loaded, or for what it does)
    static volatile int never;
    Service ro6 = {0};
    if (R_SUCCEEDED(openRo(&ro6))) {
        kaihenAttachProcess(&ro6);
        serviceClose(&ro6);
    }
    if (never) install();
#if STANDIN_DIAG == 8
    if (never) never = (int)standinPad8[0];  // (kept in the file)
#endif
#if STANDIN_DIAG == 9
    if (never) never = (int)standinPad9[0];
#endif
#elif STANDIN_DIAG == 3
    Service ro = {0};
    if (R_SUCCEEDED(openRo(&ro))) {
        kaihenAttachProcess(&ro);
        serviceClose(&ro);
    }
#endif
    return;
#endif
    const int patched = install();
    // (the saves were to be served from the card, so the tool didn't swap them: with the SDK's calls not patched the game would
    // save into the title's own. Ended here instead, before its main; the tool's option is to be turned off for this game)
    if (standinSaves.dir[0] && !patched) svcExitProcess();
    savesOpen();
    if (log_on) {
        logLine(patched ? "standin log (N Launcher): the SDK's calls are patched; errors and save/storage requests follow"
                        : "standin log (N Launcher): the SDK's calls could NOT be patched: nothing more is logged");
        logLine(save_state == 1 ? "saves: served from the card" : save_state == 2 ? "saves: the card wasn't reached" : "saves: not served by the module");
        logLine(save_temp[0] ? "temporary storage: served from the card (lfs-temporary, emptied at this start)" : "temporary storage: not served");
        logLine(save_cache[0] ? "cache storage: served from the card (lfs-cache/<index>); CreateCacheStorage answered here" : "cache storage: not served");
        if (aocOn() && !aocCount()) logLine("add-on content: turned off for this game: the game is told it has none");
        else if (aocOn()) logLineHex(card_sd ? "add-on content on the card: " : "add-on content on the card, and the card wasn't reached: ", aocCount());
    }
    if (patched) aocReconnect();
    logoEnd();
#ifdef STANDIN_SDPROBE
    sdProbe();
#endif
}
