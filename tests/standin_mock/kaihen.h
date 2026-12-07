// The part of libkaihen's <kaihen.h> the stand-in module uses, for its host test (tests/test_standin.c): the same
// types, and the calls declared here and answered by the test (an attached RO session, a HEN session, the file system
// root), so that no console is needed.
#pragma once
#include <switch.h>

enum { KaihenCodeWriteFlag_CheckExpected = BIT(0) };
typedef struct {
    u64 address;
    u32 size;
    u32 flags;
} KaihenCodeWrite;

Result kaihenWriteCode(Service* ro, const KaihenCodeWrite* writes, size_t count, const void* payload, size_t payload_size,
                       u32* out_written);
Result kaihenAttachProcess(Service* ro);
Result kaihenOpenHomebrewSession(Service* ro, Service* out);
Result henGetFilesystemRoot(Service* s, Handle* out);
