/* img_types.h includes this under MSVC. Kernel mode (WDK) has no <stdint.h>, so the fixed-size types are spelled
   out there; the PC test (tools/gpu/fwtest) uses the C library's. */
#pragma once
#include <stddef.h>
#include <limits.h>
#if defined(_KERNEL_MODE)
typedef signed char        int8_t;
typedef short              int16_t;
typedef int                int32_t;
typedef long long          int64_t;
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
typedef unsigned long long uintptr_t;
#define INT8_C(c)    c
#define INT16_C(c)   c
#define INT32_C(c)   c
#define INT64_C(c)   c##LL
#define UINT8_C(c)   c
#define UINT16_C(c)  c
#define UINT32_C(c)  c##U
#define UINT64_C(c)  c##ULL
#define INT16_MAX    0x7FFF
#define INT32_MAX    0x7FFFFFFF
#define INT64_MAX    0x7FFFFFFFFFFFFFFFLL
#define UINT16_MAX   0xFFFFU
#define UINT32_MAX   0xFFFFFFFFU
#define UINT64_MAX   0xFFFFFFFFFFFFFFFFULL
#define PRIu64 "llu"
#define PRIx64 "llx"
#define PRIX64 "llX"
#define PRIo64 "llo"
#define PRId64 "lld"
#else
#include <stdint.h>
#include <inttypes.h>
#endif
