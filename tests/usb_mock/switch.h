// Test-only USB transport facade; production uses libounce.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint8_t u8;typedef uint16_t u16;typedef uint32_t u32;typedef uint64_t u64;
typedef int Result;typedef struct {int unused;} Service;typedef struct {int unused;} Mutex;
static inline void mutexInit(Mutex* m){(void)m;}
static inline void mutexLock(Mutex* m){(void)m;}
static inline void mutexUnlock(Mutex* m){(void)m;}
static inline void svcSleepThread(uint64_t n){(void)n;}
