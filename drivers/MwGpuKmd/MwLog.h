// MwGpuKmd debug log: text in the same reserved RAM as MwGpu.sys (0x233000000, "MWGPLOG1"), read from Android
// after a warm reset with tools/gpu/gpulog.sh. SPDX-License-Identifier: MIT
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
void MwLogInit(void);
void MwLog(const char *fmt, ...);
ULONG MwLogRead(PUCHAR dst, ULONG size, ULONG *pos, ULONG *wrapped, ULONG64 *total);
#ifdef __cplusplus
class CosKmAdapter;
extern "C" {
NTSTATUS MwDisplayStart(CosKmAdapter *a, ULONG *sources, ULONG *children);
void MwDisplayStop();
bool MwDisplayActive();
void MwDisplayVsync(bool on);
void MwDisplayLogState(const char *why);
}
#endif
void MwLogStack(const char *tag);
void MwBugCheckInit(void);
void MwLogModules(void);
#ifdef __cplusplus
}
#endif
#define MW_TRACE_DDI() do { static volatile LONG _n; if (InterlockedIncrement(&_n) <= 4) MwLog("MwGpuKmd: %s\n", __FUNCTION__); } while (0)
