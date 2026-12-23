/* <inttypes.h> for kernel builds whose include path also has the user-mode UCRT (MwGpuKmd): the UCRT one pulls in
   corecrt.h, which clashes with the kernel CRT headers ntddk.h brings. Only the format macros the DDK uses. */
#pragma once
#include <stdint.h>
#ifndef PRIx64
#define PRId64 "lld"
#define PRIu64 "llu"
#define PRIx64 "llx"
#define PRIX64 "llX"
#endif
