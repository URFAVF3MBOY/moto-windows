// SPDX-License-Identifier: MIT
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
bool MwTryStart(ULONG value);
void MwTryWorks(ULONG value);
void MwTryAgain(void);
bool MwTryStartVram(ULONG value);
void MwTryWorksVram(ULONG value);
extern ULONG g_MwVram;
bool MwTryStartFlip(ULONG value);
void MwTryWorksFlip(ULONG value);
extern ULONG g_MwDirectFlip;
extern ULONG g_MwWddm24;
NTSTATUS MwDisplayStart(CosKmAdapter *a, ULONG *sources, ULONG *children);
void MwDisplayStop();
struct CosKmdAllocation;
ULONG64 MwDisplayRedirect(CosKmdAllocation *al, ULONG64 offset, ULONG64 pa);
void MwDisplayForget(CosKmdAllocation *al);
bool MwOwnPicture(const CosKmdAllocation *al);
void MwDisplayFlipPresented(CosKmdAllocation *al);
bool MwDisplayActive();
void MwDisplayVsync(bool on);
void MwDisplayPanelPower(bool on);
void MwDisplayLogState(const char *why);
}
#endif
void MwLogStack(const char *tag);
void MwBugCheckInit(void);
void MwLogModules(void);
#ifdef __cplusplus
}
#endif
#define MW_TRACE_DDI() do { static volatile LONG _n; if (InterlockedIncrement(&_n) <= 4) MwLog("gpu: %s\n", __FUNCTION__); } while (0)
