// The part of libounce's <switch.h> the stand-in module (third_party/kaihen-standin) uses, for its host test
// (tests/test_standin.c). Types and constants as libounce has them; system calls and service dispatch are the test's
// (declared here, defined there), so that what the module asks of the kernel and of the SD card is recorded.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
typedef u32 Result;
typedef u32 Handle;

#define BIT(n) (1U << (n))
#define NX_INLINE __attribute__((always_inline)) static inline
#define NX_CONSTEXPR static inline
#define INVALID_HANDLE ((Handle)0)
#define R_SUCCEEDED(res) ((res) == 0)
#define R_FAILED(res) ((res) != 0)
#define MAKERESULT(module, description) ((((module) & 0x1FF)) | ((description) & 0x1FFF) << 9)
enum { Module_Libnx = 345 };
enum { LibnxError_NotFound = 4 };

#include "hipc.h"

typedef enum { Perm_None = 0, Perm_R = 1, Perm_W = 2, Perm_X = 4, Perm_Rx = 5, Perm_Rw = 3 } Permission;
typedef struct {
    u64 addr, size;
    u32 type, attr, perm, ipc_refcount, device_refcount, padding;
} MemoryInfo;

Result svcSendSyncRequest(Handle session);
Result svcSendSyncRequestWithUserBuffer(void* buffer, u64 size, Handle session);
Result svcCloseHandle(Handle handle);
Result svcClearEvent(Handle handle);
Result svcResetSignal(Handle handle);
Result svcWaitSynchronization(s32* index, const Handle* handles, s32 count, u64 timeout);
Result svcQueryMemory(MemoryInfo* info, u32* page, u64 addr);
void svcSleepThread(s64 ns);
void __attribute__((noreturn)) svcExitProcess(void);
u64 armGetSystemTick(void);
static inline u64 armTicksToNs(u64 tick) { return tick * 625 / 12; }

enum {
    SfBufferAttr_In = BIT(0),
    SfBufferAttr_Out = BIT(1),
    SfBufferAttr_HipcMapAlias = BIT(2),
    SfBufferAttr_HipcPointer = BIT(3),
    SfBufferAttr_FixedSize = BIT(4),
    SfBufferAttr_HipcAutoSelect = BIT(5),
    SfBufferAttr_HipcMapTransferAllowsNonSecure = BIT(6),
    SfBufferAttr_HipcMapTransferAllowsNonDevice = BIT(7),
};
typedef struct {
    u32 attr0, attr1, attr2, attr3, attr4, attr5, attr6, attr7;
} SfBufferAttrs;
typedef struct {
    const void* ptr;
    size_t size;
} SfBuffer;
typedef struct Service {
    Handle session;
    u32 own_handle;
    u32 object_id;
    u16 pointer_buffer_size;
} Service;
typedef struct {
    Handle target_session;
    u32 context;
    SfBufferAttrs buffer_attrs;
    SfBuffer buffers[8];
    bool in_send_pid;
    u32 in_num_objects;
    const Service* in_objects[8];
    u32 in_num_handles;
    Handle in_handles[8];
    u32 out_num_objects;
    Service* out_objects;
} SfDispatchParams;

static inline void serviceCreate(Service* s, Handle h) {
    memset(s, 0, sizeof *s);
    s->session = h;
    s->own_handle = 1;
}
void serviceClose(Service* s);
Result serviceDispatchImpl(Service* s, u32 request_id, const void* in, u32 in_size, void* out, u32 out_size,
                           SfDispatchParams params);
#define serviceDispatch(_s, _rid, ...) serviceDispatchImpl((_s), (_rid), NULL, 0, NULL, 0, (SfDispatchParams){__VA_ARGS__})
#define serviceDispatchIn(_s, _rid, _in, ...) \
    serviceDispatchImpl((_s), (_rid), &(_in), sizeof(_in), NULL, 0, (SfDispatchParams){__VA_ARGS__})
#define serviceDispatchOut(_s, _rid, _out, ...) \
    serviceDispatchImpl((_s), (_rid), NULL, 0, &(_out), sizeof(_out), (SfDispatchParams){__VA_ARGS__})
#define serviceDispatchInOut(_s, _rid, _in, _out, ...) \
    serviceDispatchImpl((_s), (_rid), &(_in), sizeof(_in), &(_out), sizeof(_out), (SfDispatchParams){__VA_ARGS__})

enum { FsOpenMode_Read = BIT(0), FsOpenMode_Write = BIT(1), FsOpenMode_Append = BIT(2) };
enum { FsWriteOption_None = 0, FsWriteOption_Flush = BIT(0) };
