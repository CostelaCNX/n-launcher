// Host test of the service stand-in module (third_party/kaihen-standin/standin/source/standin.c), without a console:
// the module's source is compiled here against tests/standin_mock (libounce's types and message layout; the kernel,
// service dispatch and kaiHEN are this file's), and its patched system calls are driven with synthetic requests as a
// game's SDK sends them, in both forms (a session of its own, and an object in a domain). What it answers, what it
// forwards to the kernel and what it asks of the SD card are checked. All ids are synthetic.
// Build (Linux x86-64): gcc -std=gnu11 -O2 -Wall -Wextra -Werror -no-pie -pthread -Itests/standin_mock tests/test_standin.c
// (A message's buffer descriptors hold 39-bit addresses, as on the console: the test is built without PIE, so that its
// data is low, and runs on a thread whose stack is mapped below 4 GiB, where the module keeps the paths it sends.)
#define STANDIN_HOST_TEST 1
#include "../third_party/kaihen-standin/standin/source/standin.c"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

// ---- the module's other half (hooks.s), never run here ----
void standinEntry16(void) {}
void standinEntry12(void) {}
void standinEntry17(void) {}
void standinEntry18(void) {}
void standinEntry21(void) {}
void standinEntry22(void) {}
u32 standinTrampolines[64 * 4];

// ---- the SDK's SM client ----
Result nnSmInitialize(void) { return 0; }
void nnSmFinalize(void) {}
static char sm_asked[8][16];  // the services asked of SM, in order
static int sm_count;
static Result sm_applet_rc;  // what SM answers for appletOE (0x615, out of sessions: the SDK has it; 0: given)
Result nnSmGetServiceHandle(Handle* out, const char* name, size_t length) {
    if (sm_count < 8) snprintf(sm_asked[sm_count++], sizeof sm_asked[0], "%.*s", (int)length, name);
    if (length == 8 && !memcmp(name, "appletOE", 8) && sm_applet_rc) return sm_applet_rc;
    *out = 0x2001;  // ldr:ro (and appletOE when given)
    return 0;
}
// ---- the SDK's nn::oe ----
static int logo_finished;  // how many times FinishStartupLogo was called
void nnOeFinishStartupLogo(void) __asm__("_ZN2nn2oe17FinishStartupLogoEv");
void nnOeFinishStartupLogo(void) { logo_finished++; }
// The SDK's add-on content client: counted users, the session asked of SM (through the patched call) when the first comes.
static int aoc_users, aoc_finalized, aoc_initialized;
void nnAocInitialize(void) __asm__("_ZN2nn3aoc10InitializeEv");
void nnAocFinalize(void) __asm__("_ZN2nn3aoc8FinalizeEv");

// ---- the thread's message buffer ----
static u8 tls_buf[0x100] __attribute__((aligned(16)));
u8* standinHostTls(void) { return tls_buf; }

// ---- the kernel: what was sent, and an answer ----
enum { SD = 0x7001, LOG_FILE = 0x7002 };
static struct {
    Handle h;
    u8 msg[0x100];
    char path[0x301];  // the request's first pointer buffer, read while it is sent
} sent[64];
static int sent_count;
static u32 answer_result;    // what the default server answers
static int answer_tipc;      // answer as TIPC (sm's form) instead of CMIF
static u8 answered[0x100];   // what the server last wrote: the game's answer, to be found again after logging
static Handle answer_handle;  // a session handed back with the answer (0: none)
static u32 answer_word;       // a word of data after the result (a domain's object, ConvertToDomain's)

static void serve(Handle h, u8* m) {
    if (sent_count < 64) {
        sent[sent_count].h = h;
        memcpy(sent[sent_count].msg, m, 0x100);
        sent[sent_count].path[0] = 0;
        const HipcParsedRequest req = hipcParseRequest(m);
        if (req.meta.num_send_statics) {
            const char* p = hipcGetStaticAddress(&req.data.send_statics[0]);
            const size_t n = hipcGetStaticSize(&req.data.send_statics[0]);
            if (p) snprintf(sent[sent_count].path, sizeof sent[sent_count].path, "%.*s", (int)(n < 0x300 ? n : 0x300), p);
        }
        sent_count++;
    }
    memset(m, 0, 0x100);
    if (answer_tipc && answer_handle) {
        put32(m + 4, 0x80000000u | 2), put32(m + 8, 1u << 5), put32(m + 12, answer_handle), put32(m + 16, answer_result);
    } else if (answer_tipc) {
        put32(m + 4, 1), put32(m + 8, answer_result);
    } else if (answer_handle) {
        put32(m + 4, 0x80000000u | 8), put32(m + 8, 1u << 5), put32(m + 12, answer_handle);
        put32(m + 16, SFCO), put32(m + 24, answer_result);
    } else {
        put32(m + 4, 8), put32(m + 16, SFCO), put32(m + 24, answer_result), put32(m + 32, answer_word);
    }
    memcpy(answered, m, 0x100);
}
Result svcSendSyncRequest(Handle session) {
    serve(session, tls_buf);
    return 0;
}
Result svcSendSyncRequestWithUserBuffer(void* buffer, u64 size, Handle session) {
    (void)size;
    serve(session, buffer);
    return 0;
}
static int closed;
Result svcCloseHandle(Handle handle) {
    (void)handle;
    closed++;
    return 0;
}
Result svcClearEvent(Handle handle) { return (void)handle, 0; }
Result svcResetSignal(Handle handle) { return (void)handle, 0; }
Result svcWaitSynchronization(s32* index, const Handle* handles, s32 count, u64 timeout) {
    (void)handles, (void)count, (void)timeout;
    *index = 0;
    return 0;
}
// The process's memory as the test lays it out: some regions; between them, free memory up to 2^40 (none: queries fail).
static struct {
    u64 addr, size;
    u32 type, perm;
} regions[4];
static int region_count;
static u64 sdk_region;   // the region svcQueryMemory gives for the SDK's SM client (0: none)
static u64 self_region;  // the region it gives for the module's own code (0: none)
Result svcQueryMemory(MemoryInfo* info, u32* page, u64 addr) {
    (void)page;
    if (!region_count) return 0xE401;
    memset(info, 0, sizeof *info);
    if (addr == (u64)(uintptr_t)nnSmGetServiceHandle && sdk_region) addr = sdk_region;
    if (addr == (u64)(uintptr_t)gameEndsLogo && self_region) addr = self_region;
    u64 next = 1ull << 40;
    for (int k = 0; k < region_count; k++) {
        if (addr >= regions[k].addr && addr < regions[k].addr + regions[k].size) {
            info->addr = regions[k].addr, info->size = regions[k].size, info->type = regions[k].type, info->perm = regions[k].perm;
            return 0;
        }
        if (regions[k].addr > addr && regions[k].addr < next) next = regions[k].addr;
    }
    if (addr >= 1ull << 40) return 0xE401;
    u64 start = 0;
    for (int k = 0; k < region_count; k++)
        if (regions[k].addr + regions[k].size <= addr && regions[k].addr + regions[k].size > start) start = regions[k].addr + regions[k].size;
    info->addr = start, info->size = next - start;
    return 0;
}
void svcSleepThread(s64 ns) { (void)ns; }
void svcExitProcess(void) {
    fprintf(stderr, "the module ended the process\n");
    exit(3);
}
u64 armGetSystemTick(void) { return 19200000; }

// ---- kaiHEN: an attached RO session, a HEN session and the file system root ----
Result kaihenWriteCode(Service* ro, const KaihenCodeWrite* writes, size_t count, const void* payload, size_t payload_size,
                       u32* out_written) {
    (void)ro, (void)writes, (void)count, (void)payload, (void)payload_size, (void)out_written;
    return 0;
}
Result kaihenAttachProcess(Service* ro) { return (void)ro, 0; }
Result kaihenOpenHomebrewSession(Service* ro, Service* out) {
    (void)ro;
    serviceCreate(out, 0x3001);
    return 0;
}
Result henGetFilesystemRoot(Service* s, Handle* out) {
    (void)s;
    *out = 0x3002;
    return 0;
}

// ---- service dispatch: the module's own requests (the SD card, the log) ----
static struct {
    Handle session;
    u32 cmd;
    char path[0x301];
    char data[0x400];
} calls[128];
static int call_count;
// Files on the card the test lays out (the add-on content's parts): opened from the card's file system, read through them.
static struct {
    const char* path;
    const u8* data;
    u64 size;
} card_files[4];
static int card_file_count, card_reads;
void serviceClose(Service* s) { (void)s; }
Result serviceDispatchImpl(Service* s, u32 request_id, const void* in, u32 in_size, void* out, u32 out_size,
                           SfDispatchParams p) {
    (void)in_size, (void)out_size;
    if (call_count < 128) {
        calls[call_count].session = s->session;
        calls[call_count].cmd = request_id;
        calls[call_count].path[0] = calls[call_count].data[0] = 0;
        if (p.buffers[0].ptr && (p.buffer_attrs.attr0 & SfBufferAttr_HipcPointer))
            snprintf(calls[call_count].path, sizeof calls[call_count].path, "%s", (const char*)p.buffers[0].ptr);
        if (p.buffers[0].ptr && (p.buffer_attrs.attr0 & SfBufferAttr_HipcMapAlias) && (p.buffer_attrs.attr0 & SfBufferAttr_In))
            snprintf(calls[call_count].data, sizeof calls[call_count].data, "%.*s", (int)p.buffers[0].size,
                     (const char*)p.buffers[0].ptr);
        call_count++;
    }
    memset(tls_buf, 0xCC, sizeof tls_buf);  // (a real request is made in the thread's message buffer)
    if (s->session >= 0xA000 && s->session < 0xA000 + 4) {  // a file of the card's
        const int k = (int)(s->session - 0xA000);
        if (request_id == 4) *(s64*)out = (s64)card_files[k].size;  // GetSize
        if (request_id == 0) {                                         // Read(option, offset, size)
            const s64 offset = *(const s64*)((const u8*)in + 8), size = *(const s64*)((const u8*)in + 16);
            if (offset < 0 || size < 0 || (u64)(offset + size) > card_files[k].size || (u64)size > p.buffers[0].size) return 0x2EE202;
            memcpy((void*)p.buffers[0].ptr, card_files[k].data + offset, (size_t)size);
            *(s64*)out = size;
            card_reads++;
        }
        return 0;
    }
    if (s->session == SD && request_id == 8) {  // OpenFile: the test's files, the log, or none
        for (int k = 0; k < card_file_count; k++)
            if (card_files[k].path && !strcmp(calls[call_count - 1].path, card_files[k].path)) {
                serviceCreate(p.out_objects, 0xA000 + (Handle)k);
                return 0;
            }
        if (!strstr(calls[call_count - 1].path, "standin-log.txt")) return 0x202;  // (fs: not there)
    }
    if (p.out_num_objects) serviceCreate(p.out_objects, s->session == 0x3002 ? SD : LOG_FILE);
    return 0;
}

// ---- checks ----
static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: %s: failed: %s\n", __FILE__, __LINE__, __func__, #cond); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static const u64 GAME = 0x0100AAAA00BB6000ull, OTHER = 0x0100CCCC00DD0000ull;
static const u64 USER_LO = 0x1111222233334444ull, USER_HI = 0x5555666677778888ull;
static const char DIR[] = "/switch/n-launcher/0100aaaa00bb6000/lfs-save";

static void setString(volatile char* to, size_t size, const char* from) {
    for (size_t k = 0; k < size; k++) to[k] = 0;
    for (size_t k = 0; from[k] && k < size - 1; k++) to[k] = from[k];
}
/// The module as it is loaded (nothing served, nothing stood in for), and the test's records emptied.
static void reset(void) {
    memset(save_slots, 0, sizeof save_slots), memset(save_users, 0, sizeof save_users);
    save_user_count = 0, save_sd = 0, save_state = 0, save_lock = 0;
    save_temp[0] = save_cache[0] = 0;
    memset(&log_file, 0, sizeof log_file), log_at = 0, log_lines = 0, log_on = 0, log_lock = 0;
    memset(log_names, 0, sizeof log_names), log_name_count = 0;
    memset(log_users, 0, sizeof log_users), log_user_count = 0;
    memset(stood, 0, sizeof stood), memset(stood_of, 0, sizeof stood_of);
    stood_count = stood_objects = stood_handles = 0;
    setString(standinSaves.dir, sizeof standinSaves.dir, ""), standinSaves.title = 0;
    setString(standinLog.path, sizeof standinLog.path, "");
    standinAllowed.count = 0;
    sent_count = call_count = closed = 0;
    answer_result = 0, answer_tipc = 0, answer_handle = 0;
    standinAoc.count = 0, standinAoc.application = 0, setString(standinAoc.dir, sizeof standinAoc.dir, "");
    aoc_session = 0, aoc_root = 0, card_sd = 0, card_file_count = 0, card_reads = 0, answer_word = 0;
    memset(aoc_store, 0, sizeof aoc_store);
    standinLogo.mode = 0, region_count = 0, sdk_region = 0, self_region = 0, sm_count = 0, sm_applet_rc = 0x615, logo_finished = 0;
    aoc_users = aoc_finalized = aoc_initialized = 0;
}
/// The module set up as N Launcher sets it up for a game with its saves on the card, and started.
static void startServing(void) {
    reset();
    setString(standinSaves.dir, sizeof standinSaves.dir, DIR);
    standinSaves.title = GAME;
    savesOpen();
    call_count = 0;
}
static int called(u32 cmd, const char* path) {
    for (int k = 0; k < call_count; k++)
        if (calls[k].cmd == cmd && !strcmp(calls[k].path, path)) return 1;
    return 0;
}

// ---- requests as a game's SDK makes them ----
/// A CMIF request (type 4) in m: its command and the bytes after its header, in an object of a domain or not, with a
/// path in a pointer buffer when given.
static void requestFull(u8* m, u32 type, int domain, u32 object, u32 cmd, const void* raw, u32 raw_size, const char* path,
                        void* out, u64 out_size) {
    memset(m, 0, 0x100);
    const u32 size = 16 + (domain ? 16 : 0) + 16 + raw_size;
    const HipcRequest r = hipcMakeRequest(m, (HipcMetadata){.type = type, .num_send_statics = path ? 1 : 0, .num_recv_buffers = out ? 1 : 0,
                                                            .num_data_words = (size + 3) / 4});
    if (path) r.send_statics[0] = hipcMakeSendStatic(path, strlen(path) + 1, 0);
    if (out) r.recv_buffers[0] = hipcMakeBuffer(out, out_size, HipcBufferMode_Normal);
    u8* d = (u8*)(((uintptr_t)r.data_words + 15) & ~(uintptr_t)15);
    if (domain) {
        d[0] = 1, d[2] = (u8)(16 + raw_size), d[3] = (u8)((16 + raw_size) >> 8);
        put32(d + 4, object);
        d += 16;
    }
    put32(d, SFCI), put32(d + 8, cmd);
    memcpy(d + 16, raw, raw_size);
}
static void request(u8* m, int domain, u32 object, u32 cmd, const void* raw, u32 raw_size, const char* path) {
    requestFull(m, 4, domain, object, cmd, raw, raw_size, path, NULL, 0);
}
/// The same with an output array as the SDK's "auto select" sends a small one: an empty mapped buffer and a receive static.
static void requestAuto(u8* m, int domain, u32 object, u32 cmd, const void* raw, u32 raw_size, void* out, u16 out_size) {
    memset(m, 0, 0x100);
    const u32 size = 16 + (domain ? 16 : 0) + 16 + raw_size + 2;  // (and the table of the pointers' sizes)
    const HipcRequest r = hipcMakeRequest(m, (HipcMetadata){.type = 4, .num_recv_buffers = 1, .num_recv_statics = 1,
                                                            .num_data_words = (size + 3) / 4 + 4});
    r.recv_buffers[0] = hipcMakeBuffer(NULL, 0, HipcBufferMode_Normal);
    r.recv_list[0] = hipcMakeRecvStatic(out, out_size);
    u8* d = (u8*)(((uintptr_t)r.data_words + 15) & ~(uintptr_t)15);
    if (domain) {
        d[0] = 1, d[2] = (u8)(16 + raw_size), d[3] = (u8)((16 + raw_size) >> 8);
        put32(d + 4, object);
        d += 16;
    }
    put32(d, SFCI), put32(d + 8, cmd);
    memcpy(d + 16, raw, raw_size);
}
/// OpenSaveDataFileSystem's 0x48 bytes: the space, then the save's attribute.
static void saveArgs(u8* raw, u8 space, u64 program, u64 lo, u64 hi, u64 system_id, u8 kind, u16 index) {
    memset(raw, 0, 0x48);
    raw[0] = space;
    u8* a = raw + 8;
    memcpy(a, &program, 8), memcpy(a + 8, &lo, 8), memcpy(a + 16, &hi, 8), memcpy(a + 0x18, &system_id, 8);
    a[0x20] = kind, a[0x22] = (u8)index, a[0x23] = (u8)(index >> 8);
}
static u32 send21(Handle h) {
    u64 r[8] = {h};
    standinSvc(r, 0x21);
    return (u32)r[0];
}
void nnAocInitialize(void) {
    aoc_initialized++;
    if (aoc_users++) return;
    answer_tipc = 1, answer_handle = 0x999;
    memset(tls_buf, 0, sizeof tls_buf), put32(tls_buf, 17), memcpy(tls_buf + 8, "aoc:u", 5);
    send21(0x10);
    answer_tipc = 0, answer_handle = 0;
}
void nnAocFinalize(void) { aoc_finalized++, aoc_users -= aoc_users > 0; }
/// The result of an answer in m, and the session (plain) or object (domain) it carries.
static u32 plainResult(const u8* m) { return rd32(m + 4) >> 31 ? rd32(m + 24) : rd32(m + 24); }
static u32 plainSession(const u8* m) { return rd32(m + 4) >> 31 ? rd32(m + 12) : 0; }
static u32 domainResult(const u8* m) { return rd32(m + 40); }
static u32 domainObject(const u8* m) { return rd32(m + 16) ? rd32(m + 48) : 0; }

static u32 openSave(int domain, u8 space, u64 program, u64 lo, u64 hi, u64 system_id, u8 kind, u16 index) {
    u8 raw[0x48];
    saveArgs(raw, space, program, lo, hi, system_id, kind, index);
    request(tls_buf, domain, 0x8C, 51, raw, sizeof raw, NULL);
    return send21(0x1234);
}

// ---- the tests ----
static void testSavesOff(void) {
    reset();
    openSave(1, 1, 0, USER_LO, USER_HI, 0, 1, 0);
    CHECK(sent_count == 1 && sent[0].h == 0x1234);  // to fsp-srv, as it came
    CHECK(call_count == 0);
}

static void testStart(void) {
    reset();
    setString(standinSaves.dir, sizeof standinSaves.dir, DIR);
    standinSaves.title = GAME;
    savesOpen();
    CHECK(save_state == 1 && save_sd == SD);
    CHECK(called(2, DIR));
    CHECK(called(4, "/switch/n-launcher/0100aaaa00bb6000/lfs-temporary"));  // emptied at each start
    CHECK(!strcmp(save_temp, "/switch/n-launcher/0100aaaa00bb6000/lfs-temporary"));
    CHECK(!strcmp(save_cache, "/switch/n-launcher/0100aaaa00bb6000/lfs-cache"));
    reset();
    setString(standinSaves.dir, sizeof standinSaves.dir, "/lfs-save");  // (no parent below the root)
    savesOpen();
    CHECK(save_state == 1 && !save_temp[0] && !save_cache[0]);
    CHECK(!called(4, "/lfs-temporary"));
}

static void testAccountSave(void) {
    static const char user[] = "/switch/n-launcher/0100aaaa00bb6000/lfs-save/55556666777788881111222233334444";
    for (int domain = 0; domain < 2; domain++) {
        startServing();
        CHECK(openSave(domain, 1, 0, USER_LO, USER_HI, 0, 1, 0) == 0);
        CHECK(sent_count == 0);  // answered here
        CHECK(called(2, user));
        if (domain) CHECK(domainResult(tls_buf) == 0 && SAVE_OBJECT(domainObject(tls_buf)));
        else CHECK(plainResult(tls_buf) == 0 && SAVE_HANDLE(plainSession(tls_buf)));
    }
    startServing();  // asked by the game's own id
    openSave(1, 1, GAME, USER_LO, USER_HI, 0, 1, 0);
    CHECK(sent_count == 0 && domainResult(tls_buf) == 0 && SAVE_OBJECT(domainObject(tls_buf)));
}

static void testOwnApplicationPrograms(void) {
    startServing();  // another program of the game's own application (a multi-program title's): the game's save
    openSave(1, 1, GAME | 1, USER_LO, USER_HI, 0, 1, 0);
    CHECK(sent_count == 0 && domainResult(tls_buf) == 0 && SAVE_OBJECT(domainObject(tls_buf)));
    startServing();
    standinSaves.title = GAME | 1;
    openSave(1, 1, GAME, USER_LO, USER_HI, 0, 1, 0);
    CHECK(sent_count == 0 && domainResult(tls_buf) == 0 && SAVE_OBJECT(domainObject(tls_buf)));
}

static void testOtherProgramSave(void) {
    for (int domain = 0; domain < 2; domain++) {
        startServing();
        openSave(domain, 1, OTHER, USER_LO, USER_HI, 0, 1, 0);
        CHECK(sent_count == 0);  // not asked of fsp-srv: nothing opened
        CHECK(call_count == 0);  // and no folder made
        CHECK((domain ? domainResult(tls_buf) : plainResult(tls_buf)) == SAVE_NONE);
        CHECK(!(domain ? domainObject(tls_buf) : plainSession(tls_buf)));
    }
    startServing();  // an add-on's id (the game's + 0x1000) is another program
    openSave(1, 1, GAME + 0x1000, USER_LO, USER_HI, 0, 1, 0);
    CHECK(sent_count == 0 && domainResult(tls_buf) == SAVE_NONE);
}

static void testTemporaryStorage(void) {
    for (int domain = 0; domain < 2; domain++) {
        startServing();
        openSave(domain, 3, 0, 0, 0, 0, 4, 0);
        CHECK(sent_count == 0);
        CHECK(called(2, "/switch/n-launcher/0100aaaa00bb6000/lfs-temporary"));
        CHECK((domain ? domainResult(tls_buf) : plainResult(tls_buf)) == 0);
    }
}

static void testCacheStorage(void) {
    startServing();
    openSave(1, 1, 0, 0, 0, 0, 5, 0);
    CHECK(sent_count == 0 && domainResult(tls_buf) == 0 && SAVE_OBJECT(domainObject(tls_buf)));
    CHECK(called(2, "/switch/n-launcher/0100aaaa00bb6000/lfs-cache"));
    CHECK(called(2, "/switch/n-launcher/0100aaaa00bb6000/lfs-cache/0000"));
    openSave(0, 2, GAME, 0, 0, 0, 5, 0x1F);  // the card's space, another index
    CHECK(sent_count == 0 && plainResult(tls_buf) == 0 && SAVE_HANDLE(plainSession(tls_buf)));
    CHECK(called(2, "/switch/n-launcher/0100aaaa00bb6000/lfs-cache/001f"));
}

static void testLeftToFsp(void) {
    struct {
        u8 space, kind;
        u64 program, lo, system_id;
        u16 index;
    } const cases[] = {
        {0, 0, 0, 0, 0x8000000000000010ull, 0},  // a system save
        {1, 3, 0, 0, 0, 0},                       // the device save
        {1, 2, 0, 0, 0, 0},                       // BCAT's
        {1, 5, 0, USER_LO, 0, 0},                 // a cache storage with a user
        {3, 4, 0, USER_LO, 0, 0},                 // a temporary storage with a user
        {1, 1, 0, USER_LO, 0, 2},                 // an account save with an index
    };
    for (size_t k = 0; k < sizeof cases / sizeof *cases; k++) {
        startServing();
        openSave(1, cases[k].space, cases[k].program, cases[k].lo, 0, cases[k].system_id, cases[k].kind, cases[k].index);
        CHECK(sent_count == 1 && sent[0].h == 0x1234);
    }
    startServing();  // another program's, outside the user's space: as before
    openSave(1, 3, OTHER, 0, 0, 0, 4, 0);
    CHECK(sent_count == 1);
}

static void cacheArgs(u8* raw, u16 index, u64 size, u64 journal) {
    memset(raw, 0, 0x18);
    raw[0] = (u8)index, raw[1] = (u8)(index >> 8);
    memcpy(raw + 8, &size, 8), memcpy(raw + 16, &journal, 8);
}
static void testCreateCacheStorage(void) {
    u8 raw[0x20];
    static const u8 done[16] = {1};
    for (int domain = 0; domain < 2; domain++) {
        startServing();
        cacheArgs(raw, 0, 0x033B0000, 0x2C000);
        request(tls_buf, domain, 0x43, 27, raw, 0x18, NULL);
        CHECK(send21(0x5678) == 0 && sent_count == 0);
        if (domain) CHECK(domainResult(tls_buf) == 0 && !domainObject(tls_buf) && !memcmp(tls_buf + 48, done, 16));
        else CHECK(plainResult(tls_buf) == 0 && !memcmp(tls_buf + 32, done, 16));
    }
    // other services' 27, or a CreateCacheStorage of another form: to the kernel, as they came
    struct {
        u16 index;
        u64 size, journal;
        u8 pad_byte;
        u32 raw_size;
    } const others[] = {
        {0, 0x033B0001, 0x2C000, 0, 0x18},  // a size not in whole blocks
        {0, 0x033B0000, 0x2C001, 0, 0x18},
        {0, 0, 0x2C000, 0, 0x18},           // no size
        {0x100, 0x4000, 0x4000, 0, 0x18},   // an index of 256
        {0, 0x4000, 0x4000, 7, 0x18},       // its padding not zero
        {0, 0x4000, 0x4000, 0, 0x1C},       // more than its 0x18 bytes
        {0, 0x4000, 0x4000, 0, 0x14},       // fewer
    };
    for (size_t k = 0; k < sizeof others / sizeof *others; k++) {
        startServing();
        memset(raw, 0, sizeof raw);
        cacheArgs(raw, others[k].index, others[k].size, others[k].journal);
        raw[4] = others[k].pad_byte;
        request(tls_buf, 1, 0x43, 27, raw, others[k].raw_size, NULL);
        send21(0x5678);
        CHECK(sent_count == 1);
    }
    startServing();  // with a buffer
    cacheArgs(raw, 0, 0x4000, 0x4000);
    request(tls_buf, 1, 0x43, 27, raw, 0x18, "/x");
    send21(0x5678);
    CHECK(sent_count == 1);
    reset();  // saves not served by the module: the applet answers
    cacheArgs(raw, 0, 0x4000, 0x4000);
    request(tls_buf, 1, 0x43, 27, raw, 0x18, NULL);
    send21(0x5678);
    CHECK(sent_count == 1);
}

static void testSaveObjectPaths(void) {
    startServing();
    openSave(1, 1, 0, USER_LO, USER_HI, 0, 1, 0);
    const u32 fs = domainObject(tls_buf);
    CHECK(SAVE_OBJECT(fs));
    const u32 mode = 1;  // OpenFile (8) on the save's file system: sent to the card's, under the user's folder
    answer_handle = 0x7777;
    request(tls_buf, 1, fs, 8, &mode, 8, "/save.bin");
    CHECK(send21(0x1234) == 0);
    CHECK(sent_count == 1 && sent[0].h == SD);
    CHECK(!strcmp(sent[0].path, "/switch/n-launcher/0100aaaa00bb6000/lfs-save/55556666777788881111222233334444/save.bin"));
    CHECK(domainResult(tls_buf) == 0 && SAVE_OBJECT(domainObject(tls_buf)) && domainObject(tls_buf) != fs);
    answer_handle = 0;
    request(tls_buf, 1, fs, 8, &mode, 8, "/");  // the save's root is the user's folder itself
    send21(0x1234);
    CHECK(!strcmp(sent[1].path, "/switch/n-launcher/0100aaaa00bb6000/lfs-save/55556666777788881111222233334444"));
}

static void testStandIn(void) {
    reset();  // a service the title refuses (sm, TIPC): a session of the module's instead
    answer_tipc = 1, answer_result = 0x1015;
    memset(tls_buf, 0, sizeof tls_buf);
    put32(tls_buf, 17), memcpy(tls_buf + 8, "bcat:u", 6);
    CHECK(send21(0x10) == 0);
    CHECK(rd32(tls_buf + 4) >> 31 && STOOD_HANDLE(rd32(tls_buf + 12)));
    memset(tls_buf, 0, sizeof tls_buf);  // one without which nothing works: refused as SM refused it
    put32(tls_buf, 17), memcpy(tls_buf + 8, "fsp-srv", 7);
    send21(0x10);
    CHECK(shortResult(tls_buf) == 0x1015);
}

static int logged(const char* text) {
    for (int k = 0; k < call_count; k++)
        if (calls[k].session == LOG_FILE && calls[k].cmd == 1 && strstr(calls[k].data, text)) return 1;
    return 0;
}
static void testLog(void) {
    reset();
    setString(standinLog.path, sizeof standinLog.path, "/switch/n-launcher/0100aaaa00bb6000/standin-log.txt");
    savesOpen();
    CHECK(log_on && save_state == 0);  // the log alone: the saves are left to fsp-srv
    CHECK(called(8, "/switch/n-launcher/0100aaaa00bb6000/standin-log.txt"));
    // a request that comes back with an error: its line, and the game's answer as the kernel gave it
    answer_result = 0x2F6A02;
    const u32 word = 0;
    request(tls_buf, 1, 0x42, 99, &word, 4, NULL);
    send21(0x281);
    CHECK(logged("cmd=99 obj=00000042 rc=002f6a02"));
    CHECK(!memcmp(tls_buf, answered, sizeof tls_buf));
    // another service's command 1 isn't sm's GetServiceHandle
    const u8 one[8] = {1};
    request(tls_buf, 1, 0x3D, 1, one, 8, NULL);
    send21(0x281);
    CHECK(logged("cmd=1 obj=0000003d rc=002f6a02") && !logged(" sm ask="));
    // a request that succeeds and isn't about saves: no line
    const int before = call_count;
    answer_result = 0;
    request(tls_buf, 1, 0x42, 99, &word, 4, NULL);
    send21(0x281);
    CHECK(call_count == before);
    // without the log: nothing written
    startServing();
    answer_result = 0x2F6A02;
    request(tls_buf, 1, 0x42, 99, &word, 4, NULL);
    send21(0x281);
    CHECK(call_count == 0 && !memcmp(tls_buf, answered, sizeof tls_buf));
}

static int loggedAnywhere(const char* text) {
    for (int k = 0; k < call_count; k++)
        if (strstr(calls[k].data, text)) return 1;
    return 0;
}
static void testLogHidesUsers(void) {
    // the user's id as its bytes appear in a request (USER_LO, then USER_HI, little-endian), in hex: never in the log
    static const char user_hex[] = "44443333222211118888777766665555";
    reset();
    setString(standinSaves.dir, sizeof standinSaves.dir, DIR);
    standinSaves.title = GAME;
    setString(standinLog.path, sizeof standinLog.path, "/switch/n-launcher/0100aaaa00bb6000/standin-log.txt");
    savesOpen();
    CHECK(log_on && save_state == 1);
    openSave(1, 1, 0, USER_LO, USER_HI, 0, 1, 0);  // the account save: logged, the user blanked
    CHECK(logged("cmd=51") && logged("user=hidden") && logged("args=01"));
    CHECK(!loggedAnywhere(user_hex) && !loggedAnywhere("4444333322221111") && !loggedAnywhere("8888777766665555"));
    u8 raw[0x40] = {0};  // a failed request of another service carrying the same user: no bytes logged at all
    memcpy(raw, &USER_LO, 8), memcpy(raw + 8, &USER_HI, 8);
    answer_result = 0x7C;
    request(tls_buf, 1, 0x50, 5, raw, 16, NULL);
    send21(0x999);
    CHECK(logged("cmd=5 obj=00000050 rc=0000007c") && !loggedAnywhere(user_hex));
    memset(raw, 0, sizeof raw);  // a save request with the user elsewhere in its bytes (CreateSaveData's attribute first)
    memcpy(raw + 8, &USER_LO, 8), memcpy(raw + 16, &USER_HI, 8), raw[0x20] = 1;
    request(tls_buf, 1, 0x8C, 22, raw, sizeof raw, NULL);
    send21(0x1234);
    CHECK(logged("cmd=22") && !loggedAnywhere(user_hex));
    memset(raw, 0x5A, 16);  // a failed request's bytes the module never saw as a user's: not logged either
    request(tls_buf, 1, 0x50, 5, raw, 16, NULL);
    send21(0x999);
    CHECK(!loggedAnywhere("5a5a5a5a5a5a5a5a"));
    const u64 lo = 0x0102030405060708ull, hi = 0x00000000000000F1ull;  // another user, whose id ends in a zero byte
    openSave(1, 1, 0, lo, hi, 0, 1, 0);
    CHECK(!loggedAnywhere("0807060504030201f100000000000000"));
}

// ---- the startup logo ----
static u8 fake_game[0x1000] __attribute__((aligned(0x1000)));
static u8 fake_sdk[0x1000] __attribute__((aligned(0x1000)));
static u8 fake_self[0x1000] __attribute__((aligned(0x1000)));
/// A module as rtld has it in memory: its MOD0 (offset at its second word), a dynamic section naming its string table.
static void fakeModule(u8* m, const char* names, size_t size, const char* magic) {
    memset(m, 0, 0x1000);
    put32(m + 4, 0x10);
    memcpy(m + 0x10, magic, 4);
    put32(m + 0x14, 0x100 - 0x10);
    const u64 dyn[] = {5, 0x400, 10, size, 0, 0};  // DT_STRTAB, DT_STRSZ, DT_NULL
    memcpy(m + 0x100, dyn, sizeof dyn);
    memcpy(m + 0x400, names, size);
}
static void layOut(const char* names, size_t size, u32 type, u32 perm) {
    fakeModule(fake_game, names, size, "MOD0");
    regions[0].addr = (u64)(uintptr_t)fake_game, regions[0].size = sizeof fake_game;
    regions[0].type = type, regions[0].perm = perm;
    region_count = 1;
}
static int ended(void) {  // appletOE asked (taken: the SDK's applet is up), then the SDK's FinishStartupLogo called once
    return sm_count == 1 && !strcmp(sm_asked[0], "appletOE") && logo_finished == 1;
}
static void testStartupLogo(void) {
    static const char with[] = "\0nnMain\0_ZN2nn2oe17FinishStartupLogoEv\0", without[] = "\0nnMain\0_ZN2nn2oe10InitializeEv\0",
                      longer[] = "\0_ZN2nn2oe17FinishStartupLogoEvX\0";
    reset();  // the title's program doesn't end its logo: nothing done
    layOut(without, sizeof without, 3, Perm_Rx);
    logoEnd();
    CHECK(sm_count == 0 && logo_finished == 0);
    reset();  // it does, and so does the game: left to the game
    standinLogo.mode = 1;
    layOut(with, sizeof with, 3, Perm_Rx);
    logoEnd();
    CHECK(sm_count == 0 && logo_finished == 0);
    reset();  // the game doesn't: ended for it
    standinLogo.mode = 1;
    layOut(without, sizeof without, 3, Perm_Rx);
    logoEnd();
    CHECK(ended() && call_count == 0);
    reset();  // a longer name isn't the function's
    standinLogo.mode = 1;
    layOut(longer, sizeof longer, 3, Perm_Rx);
    logoEnd();
    CHECK(ended());
    reset();  // the SDK has the function; the game doesn't call it
    standinLogo.mode = 1;
    layOut(without, sizeof without, 3, Perm_Rx);
    fakeModule(fake_sdk, with, sizeof with, "MOD0");
    regions[1].addr = sdk_region = (u64)(uintptr_t)fake_sdk, regions[1].size = sizeof fake_sdk, regions[1].type = 3, regions[1].perm = Perm_Rx;
    region_count = 2;
    logoEnd();
    CHECK(ended());
    reset();  // the stand-in itself imports the function (to call it): not the game's
    standinLogo.mode = 1;
    layOut(without, sizeof without, 3, Perm_Rx);
    fakeModule(fake_self, with, sizeof with, "MOD0");
    regions[1].addr = self_region = (u64)(uintptr_t)fake_self, regions[1].size = sizeof fake_self, regions[1].type = 3, regions[1].perm = Perm_Rx;
    region_count = 2;
    logoEnd();
    CHECK(ended());
    reset();  // the name in memory that isn't a module's code, or in a module without MOD0: not the game's
    standinLogo.mode = 1;
    layOut(with, sizeof with, 4, Perm_Rw);
    logoEnd();
    CHECK(ended());
    reset();
    standinLogo.mode = 1;
    layOut(with, sizeof with, 3, Perm_Rx);
    memcpy(fake_game + 0x10, "MODX", 4);
    logoEnd();
    CHECK(ended());
    reset();  // appletOE given: the SDK's applet isn't up, FinishStartupLogo would find none: left
    standinLogo.mode = 1, sm_applet_rc = 0;
    layOut(without, sizeof without, 3, Perm_Rx);
    logoEnd();
    CHECK(sm_count == 1 && logo_finished == 0);
    reset();  // another refusal: left too
    standinLogo.mode = 1, sm_applet_rc = 0x1015;
    layOut(without, sizeof without, 3, Perm_Rx);
    logoEnd();
    CHECK(sm_count == 1 && logo_finished == 0);
    reset();  // with the log: what was done is in it
    setString(standinLog.path, sizeof standinLog.path, "/switch/n-launcher/0100aaaa00bb6000/standin-log.txt");
    savesOpen();
    call_count = 0, sm_count = 0;
    standinLogo.mode = 1;
    layOut(without, sizeof without, 3, Perm_Rx);
    logoEnd();
    CHECK(ended() && logged("startup logo: the title's program ends it, the game doesn't: ended for it"));
}

// ---- the add-on content ----
static const char AOC_DIR[] = "/switch/n-launcher/0100aaaa00bb6000/aoc";
static u8 aoc_part0[0x1000], aoc_part1[0x800];
static u8 game_buf[0x2000] __attribute__((aligned(0x1000)));
/// The module set up with add-on content 1 and 3 on the card (index 1: two parts; index 3: none there), and started.
static void startAoc(void) {
    reset();
    for (u32 k = 0; k < sizeof aoc_part0; k++) aoc_part0[k] = (u8)(k * 7 + 1);
    for (u32 k = 0; k < sizeof aoc_part1; k++) aoc_part1[k] = (u8)(k * 13 + 5);
    card_files[0].path = "/switch/n-launcher/0100aaaa00bb6000/aoc/0001/00", card_files[0].data = aoc_part0, card_files[0].size = sizeof aoc_part0;
    card_files[1].path = "/switch/n-launcher/0100aaaa00bb6000/aoc/0001/01", card_files[1].data = aoc_part1, card_files[1].size = sizeof aoc_part1;
    card_file_count = 2;
    setString(standinAoc.dir, sizeof standinAoc.dir, AOC_DIR);
    standinAoc.application = GAME, standinAoc.count = 2, standinAoc.index[0] = 1, standinAoc.index[1] = 3;
    savesOpen();
    CHECK(card_sd == SD);
    call_count = 0;
}
/// The game's aoc:u session, as SM gives it (TIPC): handle 0x777.
static void aocSession(void) {
    answer_tipc = 1, answer_handle = 0x777, answer_result = 0;
    memset(tls_buf, 0, sizeof tls_buf);
    put32(tls_buf, 17), memcpy(tls_buf + 8, "aoc:u", 5);
    send21(0x10);
    answer_tipc = 0, answer_handle = 0;
    CHECK(aoc_session == 0x777);
}
static u32 plainWord(const u8* m) { return rd32(m + 32); }
static u32 domainWord(const u8* m) { return rd32(m + 48); }
/// The SDK's aoc:u session, opened before the module patched its calls, is opened again so that the module sees it.
static void testAocReconnect(void) {
    reset();  // without add-on content on the card (the card reached, for the saves): the SDK's client left alone
    card_sd = SD, aoc_users = 1;
    aocReconnect();
    CHECK(aoc_finalized == 0 && aoc_initialized == 0 && aoc_session == 0);
    startAoc();  // with it: closed (the last user) and opened again, its session seen
    aoc_users = 1;
    aocReconnect();
    CHECK(aoc_finalized == 1 && aoc_initialized == 1 && aoc_users == 1 && aoc_session == 0x999);
    aocReconnect();  // (seen already: nothing more)
    CHECK(aoc_finalized == 1 && aoc_initialized == 1);
    startAoc();  // the card not reached: left alone
    card_sd = 0, aoc_users = 1;
    aocReconnect();
    CHECK(aoc_finalized == 0 && aoc_session == 0);
    startAoc();  // also the game's own client (two users): it stays open, the user count kept
    aoc_users = 2;
    aocReconnect();
    CHECK(aoc_finalized == 1 && aoc_initialized == 1 && aoc_users == 2 && aoc_session == 0);
}
static u32 openAocStorage(int domain, u64 id, Handle h);
/// Turned off in the menu (the game's id, none on the card): the game is told it has none; its data ids are the system's.
static void testAocOff(void) {
    u8 raw[16] = {0};
    u32 list[4];
    reset();
    standinAoc.application = GAME, standinAoc.count = 0;
    savesOpen();
    CHECK(card_sd == 0);  // (nothing to read on the card: not opened for it)
    aoc_users = 1;
    aocReconnect();  // (no card needed)
    CHECK(aoc_session == 0x999);
    sent_count = 0;
    request(tls_buf, 0, 0, 2, raw, 8, NULL);
    CHECK(send21(0x999) == 0 && sent_count == 0 && plainResult(tls_buf) == 0 && plainWord(tls_buf) == 0);
    put32(raw, 0), put32(raw + 4, 4);
    memset(list, 0xEE, sizeof list);
    requestFull(tls_buf, 4, 0, 0, 3, raw, 8, NULL, list, sizeof list);
    send21(0x999);
    CHECK(sent_count == 0 && plainWord(tls_buf) == 0 && list[0] == 0xEEEEEEEE);
    openAocStorage(0, GAME + 0x1000 + 1, 0x1234);  // (its data: the file system's)
    CHECK(sent_count == 1);
}
static void testAocService(void) {
    u8 raw[16] = {0};
    u32 list[8];
    reset();  // without add-on content on the card: the service's own answers
    answer_tipc = 1, answer_handle = 0x777;
    memset(tls_buf, 0, sizeof tls_buf), put32(tls_buf, 17), memcpy(tls_buf + 8, "aoc:u", 5);
    send21(0x10);
    answer_tipc = 0, answer_handle = 0;
    CHECK(aoc_session == 0);
    request(tls_buf, 0, 0, 2, raw, 8, NULL);
    send21(0x777);
    CHECK(sent_count == 2);
    startAoc();  // a session of its own: count, list, base id, preparation answered here
    aocSession();
    sent_count = 0;
    request(tls_buf, 0, 0, 2, raw, 8, NULL);
    CHECK(send21(0x777) == 0 && sent_count == 0 && plainResult(tls_buf) == 0 && plainWord(tls_buf) == 2);
    put32(raw, 1), put32(raw + 4, 8);  // ListAddOnContent(from 1, up to 8)
    memset(list, 0xEE, sizeof list);
    requestFull(tls_buf, 4, 0, 0, 3, raw, 8, NULL, list, sizeof list);
    send21(0x777);
    CHECK(sent_count == 0 && plainWord(tls_buf) == 1 && list[0] == 3 && list[1] == 0xEEEEEEEE);
    put32(raw, 0), put32(raw + 4, 8);
    requestFull(tls_buf, 4, 0, 0, 3, raw, 8, NULL, list, 4);  // (room for one)
    send21(0x777);
    CHECK(plainWord(tls_buf) == 1 && list[0] == 1);
    memset(list, 0xEE, sizeof list);  // (the array as a pointer buffer, the mapped one empty)
    requestAuto(tls_buf, 0, 0, 3, raw, 8, list, sizeof list);
    send21(0x777);
    CHECK(sent_count == 0 && plainWord(tls_buf) == 2 && list[0] == 1 && list[1] == 3 && list[2] == 0xEEEEEEEE);
    request(tls_buf, 0, 0, 5, raw, 0, NULL);
    send21(0x777);
    CHECK(sent_count == 0 && rd64(tls_buf + 32) == GAME + 0x1000);
    const u32 notices[] = {6, 7, 11, 12, 50};
    for (u32 k = 0; k < 5; k++) {
        request(tls_buf, 0, 0, notices[k], raw, 8, NULL);
        send21(0x777);
        CHECK(sent_count == 0 && plainResult(tls_buf) == 0);
    }
    request(tls_buf, 0, 0, 8, raw, 0, NULL);  // its event: the service's
    send21(0x777);
    CHECK(sent_count == 1 && sent[0].h == 0x777);
    request(tls_buf, 0, 0, 2, raw, 8, NULL);  // another session's command 2: not the service's
    send21(0x778);
    CHECK(sent_count == 2 && sent[1].h == 0x778);

    startAoc();  // the session made a domain: its root object answered, another object (one it handed out) left
    aocSession();
    sent_count = 0;
    answer_word = 0x21;
    requestFull(tls_buf, 5, 0, 0, 0, raw, 0, NULL, NULL, 0);  // ConvertToDomain
    send21(0x777);
    answer_word = 0;
    CHECK(sent_count == 1 && aoc_root == 0x21);
    request(tls_buf, 1, 0x21, 2, raw, 8, NULL);
    send21(0x777);
    CHECK(sent_count == 1 && domainResult(tls_buf) == 0 && domainWord(tls_buf) == 2);
    request(tls_buf, 1, 0x22, 2, raw, 8, NULL);  // (an IPurchaseEventManager's 2 is its event)
    send21(0x777);
    CHECK(sent_count == 2);
    request(tls_buf, 1, 0x21, 100, raw, 0, NULL);
    send21(0x777);
    CHECK(sent_count == 3);
}
static u32 openAocStorage(int domain, u64 id, Handle h) {
    u8 raw[16] = {0};
    memcpy(raw + 8, &id, 8);
    request(tls_buf, domain, 0x8C, 202, raw, 16, NULL);
    return send21(h);
}
static void testAocStorage(void) {
    startAoc();  // in fsp-srv's domain: index 1 given, read across its two parts, its size, then closed
    sent_count = 0;
    openAocStorage(1, GAME + 0x1000 + 1, 0x1234);
    const u32 storage = domainObject(tls_buf);
    CHECK(sent_count == 0 && domainResult(tls_buf) == 0 && AOC_OBJECT(storage));
    request(tls_buf, 1, storage, 4, NULL, 0, NULL);
    send21(0x1234);
    CHECK(domainResult(tls_buf) == 0 && rd64(tls_buf + 48) == sizeof aoc_part0 + sizeof aoc_part1);
    u8 args[16];
    const u64 at = 0xF00, size = 0x300;
    memcpy(args, &at, 8), memcpy(args + 8, &size, 8);
    memset(game_buf, 0, sizeof game_buf);
    requestFull(tls_buf, 4, 1, storage, 0, args, 16, NULL, game_buf, sizeof game_buf);
    send21(0x1234);
    CHECK(domainResult(tls_buf) == 0 && card_reads == 2 && !memcmp(game_buf, aoc_part0 + 0xF00, 0x100) &&
          !memcmp(game_buf + 0x100, aoc_part1, 0x200));
    const u64 over = 0x1700;  // running past its end: the rest zeros
    memcpy(args, &over, 8);
    memset(game_buf, 0xEE, sizeof game_buf);
    requestFull(tls_buf, 4, 1, storage, 0, args, 16, NULL, game_buf, sizeof game_buf);
    send21(0x1234);
    CHECK(domainResult(tls_buf) == 0 && !memcmp(game_buf, aoc_part1 + 0x700, 0x100) && game_buf[0x100] == 0 &&
          game_buf[0x2FF] == 0 && game_buf[0x300] == 0xEE);
    const u64 past = 0x1900;  // starting past its end: refused
    memcpy(args, &past, 8);
    const int reads_before = card_reads;
    requestFull(tls_buf, 4, 1, storage, 0, args, 16, NULL, game_buf, sizeof game_buf);
    send21(0x1234);
    CHECK(domainResult(tls_buf) == 0x2EE202 && card_reads == reads_before);  // (nothing read)
    const u64 none = 0;  // nothing to read, with an empty buffer (as X-2 asks): done, nothing read
    memcpy(args + 8, &none, 8);
    requestFull(tls_buf, 4, 1, storage, 0, args, 16, NULL, NULL, 0);
    send21(0x1234);
    CHECK(domainResult(tls_buf) == 0 && card_reads == reads_before);
    memcpy(args + 8, &size, 8);
    memcpy(args, &at, 8);  // bigger than the game's buffer: refused
    requestFull(tls_buf, 4, 1, storage, 0, args, 16, NULL, game_buf, 0x200);
    send21(0x1234);
    CHECK(domainResult(tls_buf) == 0x2EE202 && card_reads == reads_before);
    const int closed_before = closed;
    memset(tls_buf, 0, sizeof tls_buf);  // the object closed (domain message 2)
    request(tls_buf, 1, storage, 0, NULL, 0, NULL);
    {
        HipcParsedRequest req = hipcParseRequest(tls_buf);
        saveData(tls_buf, &req)[0] = 2;
    }
    send21(0x1234);
    CHECK(closed == closed_before + 2 && !aoc_store[storage & 0xFFFF].used);
    CHECK(sent_count == 0);

    startAoc();  // the id given with another title's base (the service's own base id), by its index: given too
    openAocStorage(1, 0x01007EF00011F001ull, 0x1234);
    CHECK(sent_count == 0 && AOC_OBJECT(domainObject(tls_buf)));
    startAoc();  // the system's own data, an index not on the card, and one with no parts there: the file system's, or none
    openAocStorage(1, 0x0100000000000001ull, 0x1234);
    CHECK(sent_count == 1);
    openAocStorage(1, GAME + 0x1000 + 2, 0x1234);
    CHECK(sent_count == 2);
    openAocStorage(1, GAME + 0x1000 + 3, 0x1234);
    CHECK(sent_count == 2 && domainResult(tls_buf) == SAVE_NONE && !domainObject(tls_buf));

    startAoc();  // not a domain: a session of the module's, read, then closed with the kernel's CloseHandle
    sent_count = 0;
    openAocStorage(0, GAME + 0x1000 + 1, 0x1234);
    const u32 session = plainSession(tls_buf);
    CHECK(sent_count == 0 && plainResult(tls_buf) == 0 && AOC_HANDLE(session));
    const u64 zero_at = 0, small = 0x10;
    memcpy(args, &zero_at, 8), memcpy(args + 8, &small, 8);
    requestFull(tls_buf, 4, 0, 0, 0, args, 16, NULL, game_buf, sizeof game_buf);
    send21(session);
    CHECK(plainResult(tls_buf) == 0 && !memcmp(game_buf, aoc_part0, 0x10));
    u64 r[8] = {session};
    const int closed_now = closed;
    standinSvc(r, 0x16);
    CHECK(r[0] == 0 && closed == closed_now + 2 && !aoc_store[session & 0xFFFF].used);
}

static void* runAll(void* unused) {
    (void)unused;
    testSavesOff();
    testStart();
    testAccountSave();
    testOwnApplicationPrograms();
    testOtherProgramSave();
    testTemporaryStorage();
    testCacheStorage();
    testLeftToFsp();
    testCreateCacheStorage();
    testSaveObjectPaths();
    testStandIn();
    testLog();
    testLogHidesUsers();
    testStartupLogo();
    testAocReconnect();
    testAocOff();
    testAocService();
    testAocStorage();
    return NULL;
}

int main(void) {
    if ((uintptr_t)tls_buf >> 39 || (uintptr_t)DIR >> 39) {
        fprintf(stderr, "build without PIE: the module's messages hold 39-bit addresses\n");
        return 2;
    }
    const size_t stack_size = 1 << 20;
    void* stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    pthread_attr_t attr;
    pthread_t thread;
    if (stack == MAP_FAILED || pthread_attr_init(&attr) || pthread_attr_setstack(&attr, stack, stack_size) ||
        pthread_create(&thread, &attr, runAll, NULL) || pthread_join(thread, NULL)) {
        fprintf(stderr, "no thread with a stack below 4 GiB\n");
        return 2;
    }
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("standin: all checks passed");
    return 0;
}
