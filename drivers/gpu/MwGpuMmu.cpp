// SPDX-License-Identifier: MIT
#include "CosKmd.h"
#include "CosKmdAdapter.h"
#include "CosKmdProcess.h"
#include "CosKmdAllocation.h"
#include "MwGpuHw.h"
#include "MwLog.h"
#include "MwUapi.h"

#define MW_IMPLICIT_SYSMEM_SEGMENT (m_vramBytes ? 3u : 2u)

ULONG64 CosKmAdapter::MwSegmentToPa(UINT SegmentId, ULONG64 PageAddress, bool *pOk)
{
    *pOk = true;
    if (SegmentId == kApertureSegmentId) {
        ULONG64 idx = PageAddress;
        if (idx >= (COS_APERTURE_SEGMENT_BASE_ADDRESS >> PAGE_SHIFT)) idx -= (COS_APERTURE_SEGMENT_BASE_ADDRESS >> PAGE_SHIFT);
        if (idx < m_aperturePageCount && m_aperturePageTable[idx]) return (ULONG64)m_aperturePageTable[idx] << PAGE_SHIFT;
    } else if (SegmentId == kVramSegmentId && m_vramBytes) {
        if (PageAddress < (m_vramBytes >> PAGE_SHIFT)) return m_vramPa + (PageAddress << PAGE_SHIFT);
    } else if (SegmentId == MW_IMPLICIT_SYSMEM_SEGMENT || SegmentId == 0) {
        return PageAddress << PAGE_SHIFT;
    }
    *pOk = false;
    return 0;
}

void CosKmAdapter::MwRememberTable(ULONG64 Pa, PVOID Va)
{
    LONG n = m_mwTableCount;
    for (LONG i = 0; i < n && i < (LONG)kMwTables; i++) {
        if (m_mwTables[i].Pa == Pa) { m_mwTables[i].Va = Va; return; }
    }
    LONG slot = InterlockedIncrement(&m_mwTableCount) - 1;
    if (slot < (LONG)kMwTables) { m_mwTables[slot].Va = Va; m_mwTables[slot].Pa = Pa; }
}

PVOID CosKmAdapter::MwTableVa(ULONG64 Pa)
{
    LONG n = m_mwTableCount;
    for (LONG i = 0; i < n && i < (LONG)kMwTables; i++) {
        if (m_mwTables[i].Pa == Pa) return m_mwTables[i].Va;
    }
    return NULL;
}

struct MwPtUpdate { HANDLE Process; ULONG64 Va, Time; ULONG Count, Valid, Level; };
static MwPtUpdate s_hist[4096];
static volatile LONG s_changed;
static volatile LONG s_histNext;
static struct { HANDLE Process; ULONG64 Pc; } s_roots[256];
static volatile LONG s_rootNext;

static void MwNoteRoot(HANDLE process, ULONG64 pc)
{
    LONG n = s_rootNext;
    for (ULONG i = 0; i < ARRAYSIZE(s_roots); i++) {
        ULONG k = (ULONG)(n - (LONG)i) % ARRAYSIZE(s_roots);
        if (s_roots[k].Pc != pc && s_roots[k].Process != process) continue;
        if (s_roots[k].Pc == pc && s_roots[k].Process == process) return;
        break;
    }
    ULONG k = (ULONG)InterlockedIncrement(&s_rootNext) % ARRAYSIZE(s_roots);
    s_roots[k].Process = process;
    s_roots[k].Pc = pc;
}

static ULONG64 MwReadPa(ULONG64 pa, ULONG size)
{
    MM_COPY_ADDRESS a;
    ULONG64 v = 0;
    SIZE_T got = 0;
    a.PhysicalAddress.QuadPart = (LONGLONG)pa;
    if (!NT_SUCCESS(MmCopyMemory(&v, a, size, MM_COPY_MEMORY_PHYSICAL, &got)) || got != size) return ~0ull;
    return v;
}

bool CosKmAdapter::MwVaPages(D3DGPU_PHYSICAL_ADDRESS Root, ULONG64 Va, ULONG Pages, PPFN_NUMBER Pfn)
{
    bool ok;
    if (!Va || (Va & (PAGE_SIZE - 1)) || (Va >> 40) || (ULONG64)Pages > ((1ull << 40) - Va) >> PAGE_SHIFT) return false;
    ULONG64 pc = MwSegmentToPa(Root.SegmentId, Root.SegmentOffset >> PAGE_SHIFT, &ok);
    if (!ok || !pc) return false;
    ULONG64 *pt = (ULONG64 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, PAGE_SIZE, 'tPwM');
    if (!pt) return false;
    ULONG64 have = ~0ull;
    ok = true;
    for (ULONG i = 0; ok && i < Pages; i++, Va += PAGE_SIZE) {
        if ((Va >> 21) != have) {
            ULONG64 e2 = MwReadPa(pc + ((Va >> 30) & 0x3FF) * 4, 4), pd = e2 == ~0ull ? 0 : MwHwMmuEntryPa(2, e2);
            ULONG64 e1 = pd ? MwReadPa(pd + ((Va >> 21) & 0x1FF) * 8, 8) : ~0ull, ptPa = e1 == ~0ull ? 0 : MwHwMmuEntryPa(1, e1);
            MM_COPY_ADDRESS a;
            SIZE_T got = 0;
            a.PhysicalAddress.QuadPart = (LONGLONG)ptPa;
            if (!ptPa || !NT_SUCCESS(MmCopyMemory(pt, a, PAGE_SIZE, MM_COPY_MEMORY_PHYSICAL, &got)) || got != PAGE_SIZE) { ok = false; break; }
            have = Va >> 21;
        }
        ULONG64 pa = MwHwMmuEntryPa(0, pt[(Va >> 12) & 0x1FF]);
        if (!pa) ok = false;
        else Pfn[i] = (PFN_NUMBER)(pa >> PAGE_SHIFT);
    }
    ExFreePoolWithTag(pt, 'tPwM');
    return ok;
}

extern "C" void MwMmuFault(ULONG64 Pc, ULONG64 Va)
{
    static LONG count;
    if (count++ >= 20) return;
    ULONG64 e2 = MwReadPa(Pc + ((Va >> 30) & 0x3FF) * 4, 4), pd = e2 == ~0ull ? 0 : MwHwMmuEntryPa(2, e2);
    ULONG64 e1 = pd ? MwReadPa(pd + ((Va >> 21) & 0x1FF) * 8, 8) : 0, pt = e1 == ~0ull ? 0 : MwHwMmuEntryPa(1, e1);
    ULONG64 e0 = pt ? MwReadPa(pt + ((Va >> 12) & 0x1FF) * 8, 8) : 0;
    MwLog("gpu: fault at %llx: PC %llx entry %llx, PD entry %llx, PT entry %llx: %s\n", Va, Pc, e2, e1, e0,
          e0 != ~0ull && MwHwMmuEntryPa(0, e0) ? "MAPPED (the GPU saw something else)" : "not mapped");
    ULONG64 now = KeQueryInterruptTime();
    LONG next = s_histNext, rn = s_rootNext;
    HANDLE proc = NULL;
    ULONG64 last = 0;
    for (ULONG i = 0; i < ARRAYSIZE(s_roots) && !proc; i++)
        if (s_roots[(ULONG)(rn - (LONG)i) % ARRAYSIZE(s_roots)].Pc == Pc) proc = s_roots[(ULONG)(rn - (LONG)i) % ARRAYSIZE(s_roots)].Process;
    for (ULONG i = 0; i < ARRAYSIZE(s_roots) && proc && !last; i++)
        if (s_roots[(ULONG)(rn - (LONG)i) % ARRAYSIZE(s_roots)].Process == proc) last = s_roots[(ULONG)(rn - (LONG)i) % ARRAYSIZE(s_roots)].Pc;
    MwLog("gpu:   process %p, its newest root %llx%s\n", proc, last, last != Pc ? " - NOT THE ONE USED" : "");
    for (ULONG i = 0, n = 0; i < ARRAYSIZE(s_hist) && n < 6; i++) {
        MwPtUpdate *h = &s_hist[(ULONG)(next - (LONG)i) % ARRAYSIZE(s_hist)];
        if (h->Count && (!h->Process || h->Process == proc) && Va >= h->Va && Va < h->Va + ((ULONG64)h->Count << (12 + 9 * h->Level))) {
            MwLog("gpu:   %llu ms before: process %p, %llx, %u entries of level %u, %s\n", (now - h->Time) / 10000, h->Process, h->Va,
                  h->Count, h->Level, h->Valid ? "mapped" : "unmapped");
            n++;
        }
    }
}

void CosKmAdapter::MwUpdatePageTable(const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u)
{
    UINT level = u->PageTableLevel;
    PUCHAR table = (PUCHAR)u->PageTableAddress.CpuVirtual;
    const DXGK_PTE *os = u->pPageTableEntries;
    UINT inc = u->Flags.Repeat ? 0 : 1;
    LONG n = InterlockedIncrement(&m_mwUpdates);
    ULONG bad = 0;
    bool changed = false;

    if (u->UpdateMode != DXGK_PAGETABLEUPDATE_CPU_VIRTUAL || !table || level >= COS_PAGE_TABLE_LEVEL_COUNT) {
        MwLog("gpu: page table update mode %u level %u table %p not handled\n", (ULONG)u->UpdateMode, level, table);
        return;
    }
    MwRememberTable((ULONG64)MmGetPhysicalAddress(table).QuadPart, table);
    if (n <= 4) MwLog("gpu: page table memory type %x\n", MwHwMemType(table));

    for (UINT i = 0; i < u->NumPageTableEntries; i++, os += inc) {
        bool ok = true;
        ULONG64 pa = os->Valid ? MwSegmentToPa(os->Segment, os->PageAddress, &ok) : 0;
        if (!ok) bad++;
        else if (level == 0 && os->Valid && inc && u->hAllocation)
            pa = MwDisplayRedirect((CosKmdAllocation *)u->hAllocation, u->AllocationOffsetInBytes + (ULONG64)i * PAGE_SIZE, pa);
        ULONG64 e = MwHwMmuEntry(level, os->Valid && ok, os->ReadOnly, os->CacheCoherent, pa);
        ULONG64 was = level == 2 ? ((volatile ULONG *)table)[u->StartIndex + i] : ((volatile ULONG64 *)table)[u->StartIndex + i];
        if (was != e && MwHwMmuEntryPa(level, was)) changed = true;
        if (level == 2) ((volatile ULONG *)table)[u->StartIndex + i] = (ULONG)e;
        else ((volatile ULONG64 *)table)[u->StartIndex + i] = e;
        if (level == 0 && i == 0 && os->Valid && ok) {
            m_mwLastVa = u->FirstPteVirtualAddress;
            m_mwLastPa = pa;
            m_mwLastProcess = u->hProcess;
        }
    }
    if (changed) InterlockedExchange(u->hProcess ? &((CosKmdProcess *)u->hProcess)->m_mwChanged : &s_changed, 1);
    if (!(g_MwFlags & 2)) {
        SIZE_T size = level == 2 ? 4 : 8;
        MwHwCleanRange(table + u->StartIndex * size, u->NumPageTableEntries * size);
    }
    if (u->NumPageTableEntries) {
        MwPtUpdate *h = &s_hist[(ULONG)InterlockedIncrement(&s_histNext) % ARRAYSIZE(s_hist)];
        h->Process = u->hProcess;
        h->Va = u->FirstPteVirtualAddress;
        h->Count = u->NumPageTableEntries;
        h->Valid = (ULONG)u->pPageTableEntries->Valid;
        h->Level = level;
        h->Time = KeQueryInterruptTime();
    }
    if (n <= 12 || bad) {
        MwLog("gpu: PT update %u: level %u, entries %u from %u%s, table pa %llx, first PTE seg %u page %llx valid %u, VA %llx%s\n",
              n, level, u->NumPageTableEntries, u->StartIndex, u->Flags.Repeat ? " (repeat)" : "",
              (ULONG64)MmGetPhysicalAddress(table).QuadPart, (ULONG)u->pPageTableEntries->Segment,
              (ULONG64)u->pPageTableEntries->PageAddress, (ULONG)u->pPageTableEntries->Valid,
              (ULONG64)u->FirstPteVirtualAddress, bad ? " - SOME ENTRIES NOT TRANSLATED" : "");
    }
}

void CosKmAdapter::MwNewRoot(CosKmdProcess *proc, D3DGPU_PHYSICAL_ADDRESS Root)
{
    static volatile LONG s_n;
    bool ok;
    ULONG64 pc = MwSegmentToPa(Root.SegmentId, Root.SegmentOffset >> PAGE_SHIFT, &ok), was = proc ? MwHwMemCtxPc(proc->m_memCtx) : 0;
    if (!was || pc == was) return;
    if (ok) MwNoteRoot(proc, pc);
    BOOLEAN done = ok && KeGetCurrentIrql() <= APC_LEVEL && MwHwMmuFlush(&proc->m_memCtx, pc);
    if (InterlockedIncrement(&s_n) <= 40)
        MwLog("gpu: process %p has a new root: %llx -> %llx (seg %u offset %llx), IRQL %u: %s\n", proc, was, pc, Root.SegmentId,
              (ULONG64)Root.SegmentOffset, (ULONG)KeGetCurrentIrql(), done ? "in use" : "NOT TAKEN OVER");
}

void CosKmAdapter::MwFlushTlb(const DXGK_BUILDPAGINGBUFFER_FLUSHTLB *f)
{
    LONG n = InterlockedIncrement(&m_mwFlushes);
    bool ok;
    ULONG64 root = MwSegmentToPa(f->RootPageTableAddress.SegmentId, f->RootPageTableAddress.SegmentOffset >> PAGE_SHIFT, &ok);
    root += f->RootPageTableAddress.SegmentOffset & (PAGE_SIZE - 1);
    CosKmdProcess *proc = (CosKmdProcess *)f->hProcess;

    if (!ok) {
        MwLog("gpu: TLB flush: root seg %u offset %llx not translated\n", f->RootPageTableAddress.SegmentId,
              (ULONG64)f->RootPageTableAddress.SegmentOffset);
        return;
    }
    if (proc) MwNoteRoot(proc, root);
    LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
    bool later = !(g_MwFlags & 0x100) && proc && !(InterlockedExchange(&proc->m_mwChanged, 0) | InterlockedExchange(&s_changed, 0)) &&
                 MwHwMmuFlushLater(proc->m_memCtx, root);
    BOOLEAN flushed = later ? TRUE : proc ? MwHwMmuFlush(&proc->m_memCtx, root) : FALSE;
    MwStatAdd(later ? MW_STAT_TLB_LATER : MW_STAT_TLB, 1);
    if (!later) MwStatAdd(MW_STAT_TLB_TIME, KeQueryPerformanceCounter(NULL).QuadPart - q);
    if (n <= 8) {
        MwLog("gpu: TLB flush %u: process %p root %llx (seg %u offset %llx), VA %llx-%llx, firmware invalidate %s\n",
              n, proc, root, f->RootPageTableAddress.SegmentId, (ULONG64)f->RootPageTableAddress.SegmentOffset,
              (ULONG64)f->StartVirtualAddress, (ULONG64)f->EndVirtualAddress, flushed ? "ok" : "not done");
    }

    if (m_mwLastVa && m_mwLastProcess == f->hProcess) {
        ULONG64 va = m_mwLastVa, pd = 0, pt = 0, page = 0;
        PVOID pcVa = MwTableVa(root & ~(ULONG64)(PAGE_SIZE - 1)), pdVa = NULL, ptVa = NULL;
        if (pcVa) pd = MwHwMmuEntryPa(2, ((volatile ULONG *)pcVa)[(va >> 30) & 0x3FF]);
        if (pd) pdVa = MwTableVa(pd);
        if (pdVa) pt = MwHwMmuEntryPa(1, ((volatile ULONG64 *)pdVa)[(va >> 21) & 0x1FF]);
        if (pt) ptVa = MwTableVa(pt);
        if (ptVa) page = MwHwMmuEntryPa(0, ((volatile ULONG64 *)ptVa)[(va >> 12) & 0x1FF]);
        if (n <= 8) {
            MwLog("gpu: walk VA %llx: PC %llx -> PD %llx -> PT %llx -> page %llx, expected %llx: %s\n",
                  va, root, pd, pt, page, m_mwLastPa, page == m_mwLastPa ? "OK" : "MISMATCH");
        }
        m_mwLastVa = 0;
    }
}
