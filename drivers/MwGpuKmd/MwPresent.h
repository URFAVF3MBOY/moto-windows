#pragma once

#define MW_PRESENT_MAGIC    0x6270776Du
#define MW_PRESENT_MAX_RECTS 48u

struct CosKmdAllocation;

typedef struct {
    ULONG               Fill;
    ULONG               Color;
    ULONG               NumRects;
    ULONG               Reserved;
    CosKmdAllocation   *Src;
    CosKmdAllocation   *Dst;
    RECT                SrcRect;
    RECT                DstRect;
    RECT                Rects[MW_PRESENT_MAX_RECTS];
} MW_PRESENT_OP;

extern "C" void MwPresentRun(const MW_PRESENT_OP *op);
