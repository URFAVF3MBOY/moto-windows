// MwGpuKmd: WDDM GpuMmu page tables in the PowerVR MMU v4 format.
//
// VidMm (DXGK_PAGETABLEUPDATE_CPU_VIRTUAL) hands over its own DXGK_PTEs and a CPU mapping of the table to fill; the
// entries written there are what the GPU's MMU reads (MwHwMmuEntry). Page tables live in the aperture segment,
// which this GPU doesn't have in hardware: an aperture page is whatever system page VidMm mapped there
// (m_aperturePageTable), so segment addresses are turned into physical ones before they go into an entry.
// At a TLB flush the process gets a firmware memory context pointing at its root (the page catalogue) and the
// firmware invalidates the MMU caches. The last leaf mapping written is walked through the tables in software at
// the next flush of the same process, as a check.
// SPDX-License-Identifier: MIT
#include "CosKmd.h"
#include "CosKmdAdapter.h"
#include "CosKmdProcess.h"
#include "MwGpuHw.h"
#include "MwLog.h"

#define MW_IMPLICIT_SYSMEM_SEGMENT 2

ULONG64 CosKmAdapter::MwSegmentToPa(UINT SegmentId, ULONG64 PageAddress, bool *pOk)
{
    *pOk = true;
    if (SegmentId == kApertureSegmentId) {
        ULONG64 idx = PageAddress;
        if (idx >= (COS_APERTURE_SEGMENT_BASE_ADDRESS >> PAGE_SHIFT)) idx -= (COS_APERTURE_SEGMENT_BASE_ADDRESS >> PAGE_SHIFT);
        if (idx < m_aperturePageCount && m_aperturePageTable[idx]) return (ULONG64)m_aperturePageTable[idx] << PAGE_SHIFT;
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

void CosKmAdapter::MwUpdatePageTable(const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u)
{
    UINT level = u->PageTableLevel;
    PUCHAR table = (PUCHAR)u->PageTableAddress.CpuVirtual;
    const DXGK_PTE *os = u->pPageTableEntries;
    UINT inc = u->Flags.Repeat ? 0 : 1;
    LONG n = InterlockedIncrement(&m_mwUpdates);
    ULONG bad = 0;

    if (u->UpdateMode != DXGK_PAGETABLEUPDATE_CPU_VIRTUAL || !table || level >= COS_PAGE_TABLE_LEVEL_COUNT) {
        MwLog("MwGpuKmd: page table update mode %u level %u table %p not handled\n", (ULONG)u->UpdateMode, level, table);
        return;
    }
    MwRememberTable((ULONG64)MmGetPhysicalAddress(table).QuadPart, table);

    for (UINT i = 0; i < u->NumPageTableEntries; i++, os += inc) {
        bool ok = true;
        ULONG64 pa = os->Valid ? MwSegmentToPa(os->Segment, os->PageAddress, &ok) : 0;
        if (!ok) bad++;
        ULONG64 e = MwHwMmuEntry(level, os->Valid && ok, os->ReadOnly, os->CacheCoherent, pa);
        if (level == 2) ((volatile ULONG *)table)[u->StartIndex + i] = (ULONG)e;
        else ((volatile ULONG64 *)table)[u->StartIndex + i] = e;
        if (level == 0 && i == 0 && os->Valid && ok) {
            m_mwLastVa = u->FirstPteVirtualAddress;
            m_mwLastPa = pa;
            m_mwLastProcess = u->hProcess;
        }
    }
    if (n <= 12 || bad) {
        MwLog("MwGpuKmd: PT update %u: level %u, entries %u from %u%s, table pa %llx, first PTE seg %u page %llx valid %u, VA %llx%s\n",
              n, level, u->NumPageTableEntries, u->StartIndex, u->Flags.Repeat ? " (repeat)" : "",
              (ULONG64)MmGetPhysicalAddress(table).QuadPart, (ULONG)u->pPageTableEntries->Segment,
              (ULONG64)u->pPageTableEntries->PageAddress, (ULONG)u->pPageTableEntries->Valid,
              (ULONG64)u->FirstPteVirtualAddress, bad ? " - SOME ENTRIES NOT TRANSLATED" : "");
    }
}

void CosKmAdapter::MwFlushTlb(const DXGK_BUILDPAGINGBUFFER_FLUSHTLB *f)
{
    LONG n = InterlockedIncrement(&m_mwFlushes);
    bool ok;
    ULONG64 root = MwSegmentToPa(f->RootPageTableAddress.SegmentId, f->RootPageTableAddress.SegmentOffset >> PAGE_SHIFT, &ok);
    root += f->RootPageTableAddress.SegmentOffset & (PAGE_SIZE - 1);
    CosKmdProcess *proc = (CosKmdProcess *)f->hProcess;

    if (!ok) {
        MwLog("MwGpuKmd: TLB flush: root seg %u offset %llx not translated\n", f->RootPageTableAddress.SegmentId,
              (ULONG64)f->RootPageTableAddress.SegmentOffset);
        return;
    }
    BOOLEAN flushed = proc ? MwHwMmuFlush(&proc->m_memCtx, root) : FALSE;
    if (n <= 8) {
        MwLog("MwGpuKmd: TLB flush %u: process %p root %llx (seg %u offset %llx), VA %llx-%llx, firmware invalidate %s\n",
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
            MwLog("MwGpuKmd: walk VA %llx: PC %llx -> PD %llx -> PT %llx -> page %llx, expected %llx: %s\n",
                  va, root, pd, pt, page, m_mwLastPa, page == m_mwLastPa ? "OK" : "MISMATCH");
        }
        m_mwLastVa = 0;
    }
}
