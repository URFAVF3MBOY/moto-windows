// SPDX-License-Identifier: MIT
#pragma once

#define MW_TEST_ALLOCATION_MAGIC 0x6174776Du
typedef struct {
    unsigned int Magic;
    unsigned int SizeBytes;
} MW_TEST_ALLOCATION;

#define MW_CONTEXT_MAGIC   0x6378776Du
#define MW_CTX_NULL        0u
#define MW_CTX_COMPUTE     1u
#define MW_CTX_TRANSFER    2u
#define MW_CTX_RENDER      3u
#define MW_CTX_MAX_STATIC  256u
typedef struct {
    unsigned int  Magic;
    unsigned int  Type;
    unsigned int  StaticSize;
    unsigned int  Reserved;
    unsigned char Static[MW_CTX_MAX_STATIC];
} MW_CONTEXT_DESC;

#define MW_JOB_MAGIC       0x626A776Du
#define MW_JOB_MAX_CMD     1024u
#define MW_SUBMIT_KMD_AREA 64u
typedef struct {
    unsigned char Kmd[MW_SUBMIT_KMD_AREA];
    unsigned int  Magic;
    unsigned int  CmdSize;
    unsigned char Cmd[MW_JOB_MAX_CMD];
} MW_SUBMIT;

#define MW_JOB_XFER_MAGIC  0x786A776Du
typedef struct {
    unsigned int  CmdSize, StaticSize;
    unsigned char Static[256];
    unsigned char Cmd[512];
} MW_XFER_JOB;

typedef struct {
    unsigned int HwrtFwAddr;
    unsigned int TaSize, D3Size, PrSize;
} MW_RENDER_JOB;

#define MW_ESCAPE_MAGIC        0x6365776Du
#define MW_ESC_CREATE_FREELIST 1u
#define MW_ESC_CREATE_HWRT     2u
#define MW_ESC_DESTROY_FREELIST 3u
#define MW_ESC_DESTROY_HWRT    4u
typedef struct {
    unsigned int Magic, Op;
    int          Status;
    unsigned int Reserved;
} MW_ESCAPE_HDR;

typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long StateVa, StateCpu, BufSize;
    unsigned int       MaxPages, InitPages, GrowPages, GrowThreshold;
    unsigned int       FwAddr, Id;
} MW_ESC_FREELIST;

typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long TailPtrsVa, VHeapTableVa, PPPMultiSampleCtl, MListsVa, PMStatesVa, PMStatesCpu, PMSecureStatesVa;
    unsigned int       LocalFwAddr, LocalMaxPages, GlobalFwAddr, GlobalMaxPages;
    unsigned int       ISPMergeLowerX, ISPMergeLowerY, ISPMergeScaleX, ISPMergeScaleY, ISPMergeUpperX, ISPMergeUpperY;
    unsigned int       PPPScreen, RgnStride, TEAA, TEMTILE1, TEMTILE2, TEScreen, TPCSize, TPCStride, MaxRTs;
    unsigned int       FwAddr[2];
} MW_ESC_HWRT;

typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned int       FwAddr, Reserved;
} MW_ESC_DESTROY;

#define MW_ESC_CACHE_OP        5u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long Va, Size;
    unsigned int       Op, Reserved;
} MW_ESC_CACHE;

#define MW_ESC_READ_SCREEN     6u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long Va, Size;
    unsigned int       Pitch, Width, Height, Frames, Rotation, Reserved;
} MW_ESC_SCREEN;

#define MW_ESC_READ_LOG        7u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long Va, Size, Total;
    unsigned int       Len, Pos, Wrapped, Reserved;
} MW_ESC_LOG;

#define MW_ESC_VA_INFO         8u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long Va, Pa;
} MW_ESC_VAINFO;

#define MW_ESC_TEST            9u
#define MW_TEST_TRACE          0x200u
#define MW_RETIRE_EACH         0x400u
#define MW_TEST_CHAIN          0x800u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned int       Set, Flags, Starts, Reserved;
} MW_ESC_TESTSW;

#define MW_ESC_STATS           10u
#define MW_STAT_TICKS          0u
#define MW_STAT_FLIPS          1u
#define MW_STAT_FLIP_PHASE     2u
#define MW_STAT_FLIP_REPORT    3u
#define MW_STAT_SHOWS          4u
#define MW_STAT_SHOW_TIME      5u
#define MW_STAT_SHOW_FLUSH     6u
#define MW_STAT_JOBS           7u
#define MW_STAT_JOB_TIME       9u
#define MW_STAT_TLB            11u
#define MW_STAT_TLB_LATER      12u
#define MW_STAT_TLB_TIME       13u
#define MW_STAT_SLC_TIME       14u
#define MW_STAT_JOBS_BEHIND    15u
#define MW_STAT_COUNT          16u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long Freq, V[MW_STAT_COUNT];
} MW_ESC_STATISTICS;

#define MW_ESC_FAULTS          12u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned int       Count, TestPid;
} MW_ESC_FAULTCOUNT;

#define MW_ESC_CLOCK           11u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned int       Set, MaxMhz, Fixed;
    unsigned int       Mhz, MicroVolt, TempDeci, LimitMhz, BusyPercent;
    unsigned int       Switches, HeatDowns, Refused, MeasuredKhz;
} MW_ESC_CLOCKCTL;

#define MW_ESC_FLIP_WAIT       14u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned long long Va, Value;
} MW_ESC_FLIPWAIT;

#define MW_ESC_DRAM            13u
#define MW_DRAM_REGS           24u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned int       Set, Level, Count, Reserved;
    unsigned int       Off[MW_DRAM_REGS], Regs[MW_DRAM_REGS];
} MW_ESC_DRAMCTL;

#define MW_ESC_VIDEO_OP        15u
#define MW_VIDEO_OPEN          1u
#define MW_VIDEO_DECODE        2u
#define MW_VIDEO_CLOSE         3u
typedef struct {
    MW_ESCAPE_HDR      Hdr;
    unsigned int       Cmd, Session, Width, Height;
    unsigned long long BitsVa, OutVa, OutSize;
    unsigned int       BitsSize, HeaderSize, Pitch, Error, DecodeUs, CopyUs;
} MW_ESC_VIDEO;
