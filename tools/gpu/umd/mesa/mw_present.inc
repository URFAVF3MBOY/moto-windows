/* SPDX-License-Identifier: MIT */
#include "winddk_compat.h"
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdarg.h>
#include "util/u_inlines.h"
#include "util/os_time.h"

struct MwCosAllocationExchange
{
   UINT                    m_magic;
   D3D10DDIRESOURCE_TYPE   m_resourceDimension;
   D3D10DDI_MIPINFO        m_mip0Info;
   UINT                    m_usage;
   UINT                    m_bindFlags;
   UINT                    m_mapFlags;
   UINT                    m_miscFlags;
   DXGI_FORMAT             m_format;
   DXGI_SAMPLE_DESC        m_sampleDesc;
   UINT                    m_mipLevels;
   UINT                    m_arraySize;
   bool                    m_isPrimary;
   DXGI_DDI_PRIMARY_DESC   m_primaryDesc;
   UINT                    m_hwLayout;
   UINT                    m_hwWidthPixels;
   UINT                    m_hwHeightPixels;
   UINT                    m_hwSizeBytes;
   bool                    m_shared;
   bool                    m_cpuVisible;
   UINT64                  m_dataSize;
   UINT                    m_textureLayout;
};

static void
mw_log(const char *fmt, ...)
{
   FILE *f = fopen("C:\\mwgpu\\umd.log", "a");
   if (!f)
      return;
   va_list ap;
   va_start(ap, fmt);
   fprintf(f, "%lu: ", GetCurrentProcessId());
   vfprintf(f, fmt, ap);
   fputc('\n', f);
   va_end(ap);
   fclose(f);
}

#define MW_LOG_FIRST(n, ...) do { static LONG c; if (InterlockedIncrement(&c) <= (n)) mw_log(__VA_ARGS__); } while (0)

static LONG CALLBACK
mw_veh(EXCEPTION_POINTERS *ep)
{
   static volatile LONG n;
   DWORD code = ep->ExceptionRecord->ExceptionCode;
   if (code < 0xC0000000u || code == 0xE06D7363u || InterlockedIncrement(&n) > 8)
      return EXCEPTION_CONTINUE_SEARCH;
   char mod[MAX_PATH] = "?", line[512];
   HMODULE hm = NULL;
   ULONG_PTR pc = (ULONG_PTR)ep->ExceptionRecord->ExceptionAddress;
   if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          (LPCSTR)pc, &hm))
      GetModuleFileNameA(hm, mod, sizeof(mod));
   int len = _snprintf_s(line, sizeof(line), _TRUNCATE,
                         "%lu: exception %08lx at %p (%s+%llx), info %llx %llx %llx, thread %lu, lr %llx\r\n",
                         GetCurrentProcessId(), code, (void *)pc, mod, (unsigned long long)(pc - (ULONG_PTR)hm),
                         (unsigned long long)ep->ExceptionRecord->ExceptionInformation[0],
                         (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1],
                         (unsigned long long)ep->ExceptionRecord->ExceptionInformation[2], GetCurrentThreadId(),
#if defined(_M_ARM64)
                         (unsigned long long)ep->ContextRecord->Lr
#else
                         0ull
#endif
                         );
   HANDLE f = CreateFileA("C:\\mwgpu\\umd.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                          OPEN_ALWAYS, 0, NULL);
   if (f != INVALID_HANDLE_VALUE) {
      DWORD w;
      if (len > 0) WriteFile(f, line, (DWORD)len, &w, NULL);
      CloseHandle(f);
   }
   return EXCEPTION_CONTINUE_SEARCH;
}

static void
mw_veh_install(void)
{
   static volatile LONG once;
   if (InterlockedExchange(&once, 1) == 0) {
      HMODULE self;
      GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)mw_veh, &self);
      AddVectoredExceptionHandler(1, mw_veh);
   }
}

static bool
mw_read_bgra(struct pipe_context *pipe, struct pipe_resource *res, uint8_t *dst, size_t pitch)
{
   const unsigned w = res->width0, h = res->height0;
   struct pipe_transfer *t = NULL;
   const uint8_t *map = (const uint8_t *)pipe_texture_map(pipe, res, 0, 0, PIPE_MAP_READ, 0, 0, w, h, &t);
   if (!map)
      return false;
   const bool swap = res->format == PIPE_FORMAT_R8G8B8A8_UNORM || res->format == PIPE_FORMAT_R8G8B8X8_UNORM ||
                     res->format == PIPE_FORMAT_R8G8B8A8_SRGB || res->format == PIPE_FORMAT_R8G8B8X8_SRGB;
   for (unsigned y = 0; y < h; y++) {
      const uint32_t *s = (const uint32_t *)(map + (size_t)y * t->stride);
      uint32_t *d = (uint32_t *)(dst + (size_t)y * pitch);
      if (swap)
         for (unsigned x = 0; x < w; x++) {
            uint32_t p = s[x];
            d[x] = (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu);
         }
      else
         memcpy(d, s, (size_t)w * 4);
   }
   pipe_texture_unmap(pipe, t);
   return true;
}

static bool
mw_paging_queue(Device *dev)
{
   if (dev->mw_pagingQueue)
      return true;
   if (!dev->KTCallbacks.pfnCreatePagingQueueCb)
      return false;
   D3DDDICB_CREATEPAGINGQUEUE pq;
   memset(&pq, 0, sizeof(pq));
   pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
   HRESULT hr = dev->KTCallbacks.pfnCreatePagingQueueCb(dev->hDevice, &pq);
   if (FAILED(hr)) {
      mw_log("CreatePagingQueue: %08lx", (unsigned long)hr);
      return false;
   }
   dev->mw_pagingQueue = pq.hPagingQueue;
   dev->mw_pagingFence = (volatile UINT64 *)pq.FenceValueCPUVirtualAddress;
   return true;
}

void APIENTRY CreateResource_orig(D3D10DDI_HDEVICE, const D3D10DDIARG_CREATERESOURCE *, D3D10DDI_HRESOURCE,
                                  D3D10DDI_HRTRESOURCE);
void APIENTRY DestroyResource_orig(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE);
void APIENTRY OpenResource_orig(D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE *, D3D10DDI_HRESOURCE,
                                D3D10DDI_HRTRESOURCE);

extern "C" bool
mw_is_dwm(void)
{
   char exe[MAX_PATH] = "";
   GetModuleFileNameA(NULL, exe, sizeof(exe));
   const char *name = strrchr(exe, '\\');
   return name && !_stricmp(name + 1, "dwm.exe");
}

extern "C" unsigned
mw_umd_flags(void)
{
   static volatile LONG cached = -1;
   if (cached >= 0)
      return (unsigned)cached;
   DWORD v = 0, n = sizeof(v);
   char e[16] = "";
   if (GetEnvironmentVariableA("MW_UMD", e, sizeof(e)) && e[0]) {
      v = strtoul(e, NULL, 16);
   } else {
      if (RegGetValueA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services\\gpu", "MwUmd", RRF_RT_REG_DWORD, NULL, &v, &n))
         v = 0;
      if (!mw_is_dwm())
         v >>= 4;
   }
   v &= 0xf;
   if (InterlockedExchange(&cached, (LONG)v) < 0 && v)
      mw_log("library switches %x", (unsigned)v);
   return v;
}

extern "C" void
mw_thread_priority(void *thread)
{
   const int p = GetThreadPriority(GetCurrentThread());
   if (p != THREAD_PRIORITY_ERROR_RETURN)
      SetThreadPriority(*(HANDLE *)thread, p);
}

struct mw_esc { unsigned int Magic, Op; int Status; unsigned int Reserved; unsigned long long Va, Pa; };
static bool
mw_escape(unsigned op, unsigned long long va, struct mw_esc *out, unsigned long long pa = 0)
{
   typedef LONG (APIENTRY *enum_fn)(D3DKMT_ENUMADAPTERS2 *);
   typedef LONG (APIENTRY *esc_fn)(const D3DKMT_ESCAPE *);
   static D3DKMT_HANDLE ad;
   static esc_fn esc_p;
   struct mw_esc e;
   HMODULE g = GetModuleHandleA("gdi32.dll");
   if (!g) g = LoadLibraryA("gdi32.dll");
   if (!g) return false;
   if (!esc_p) esc_p = (esc_fn)GetProcAddress(g, "D3DKMTEscape");
   enum_fn enum_p = (enum_fn)GetProcAddress(g, "D3DKMTEnumAdapters2");
   if (!esc_p || !enum_p) return false;
   for (int pass = 0; pass < 2; pass++) {
      D3DKMT_ENUMADAPTERS2 ea;
      D3DKMT_ADAPTERINFO ai[16];
      UINT na = 0;
      if (!ad || pass) {
         memset(&ea, 0, sizeof(ea));
         ea.NumAdapters = 16;
         ea.pAdapters = ai;
         if (enum_p(&ea) < 0) return false;
         na = ea.NumAdapters;
      }
      for (UINT i = 0; i <= na; i++) {
         D3DKMT_HANDLE h = (ad && !pass) ? ad : (i < na ? ai[i].hAdapter : 0);
         if (!h) break;
         D3DKMT_ESCAPE x;
         memset(&e, 0, sizeof(e));
         memset(&x, 0, sizeof(x));
         e.Magic = 0x6365776Du; e.Op = op; e.Status = -1; e.Va = va; e.Pa = pa;
         x.hAdapter = h;
         x.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
         x.pPrivateDriverData = &e;
         x.PrivateDriverDataSize = sizeof(e);
         if (esc_p(&x) >= 0 && e.Status == 0) { ad = h; *out = e; return true; }
         if (ad && !pass) break;
      }
   }
   return false;
}

static bool
mw_va_info(const void *va, unsigned long long *pa)
{
   struct mw_esc e;
   if (!mw_escape(8, (ULONG_PTR)va, &e))
      return false;
   *pa = e.Pa;
   return true;
}

static bool
mw_lost_a_job(Device *dev)
{
   static int dwm = -1;
   static ULONGLONG last;
   if (dwm < 0) {
      char exe[MAX_PATH] = "";
      GetModuleFileNameA(NULL, exe, sizeof(exe));
      const char *name = strrchr(exe, '\\');
      dwm = name && !_stricmp(name + 1, "dwm.exe");
   }
   struct mw_esc e;
   if (!dwm || !mw_escape(12, 0, &e))
      return false;
   const UINT n = (UINT)e.Va;
   if (!dev->mw_faultsKnown || n < dev->mw_faults) {
      dev->mw_faultsKnown = true;
      dev->mw_faults = n;
      return false;
   }
   if (n == dev->mw_faults || (last && GetTickCount64() - last < 15000))
      return false;
   last = GetTickCount64();
   dev->mw_faults = n;
   return true;
}

static void
mw_resident_locked(Device *dev, Resource *r)
{
   HRESULT hr;
   if (mw_paging_queue(dev) && dev->KTCallbacks.pfnMakeResidentCb) {
      UINT prio = D3DDDI_ALLOCATIONPRIORITY_MAXIMUM;
      D3DDDI_MAKERESIDENT mr;
      memset(&mr, 0, sizeof(mr));
      mr.hPagingQueue = dev->mw_pagingQueue;
      mr.NumAllocations = 1;
      mr.AllocationList = &r->mw_alloc;
      mr.PriorityList = &prio;
      hr = dev->KTCallbacks.pfnMakeResidentCb(dev->hDevice, &mr);
      if (hr == E_PENDING || (SUCCEEDED(hr) && mr.PagingFenceValue))
         for (int ms = 0; ms < 5000 && dev->mw_pagingFence && *dev->mw_pagingFence < mr.PagingFenceValue; ms++)
            Sleep(1);
      if (FAILED(hr) && hr != E_PENDING)
         mw_log("MakeResident: %08lx", (unsigned long)hr);
   }
   if (dev->KTCallbacks.pfnLock2Cb) {
      D3DDDICB_LOCK2 lk;
      memset(&lk, 0, sizeof(lk));
      lk.hAllocation = r->mw_alloc;
      hr = dev->KTCallbacks.pfnLock2Cb(dev->hDevice, &lk);
      if (FAILED(hr))
         mw_log("Lock2: %08lx", (unsigned long)hr);
      else
         r->mw_cpu = (uint8_t *)lk.pData;
   }
   if (r->mw_cpu) {
      static LONG n;
      if (InterlockedIncrement(&n) <= 12) {
         unsigned long long pa = ~0ull;
         mw_va_info(r->mw_cpu, &pa);
         mw_log("allocation %x locked at %p: physical %llx", (unsigned)r->mw_alloc, r->mw_cpu, pa);
      }
   }
}

#define MW_SCAN_MARK 0x6E616373u

static bool
mw_own_picture(const D3D10DDIARG_CREATERESOURCE *pc)
{
   const DXGI_DDI_PRIMARY_DESC *pd = pc->pPrimaryDesc;
   if (!pd || !(pc->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED))
      return false;
   const UINT w = pc->pMipInfoList[0].TexelWidth, h = pc->pMipInfoList[0].TexelHeight;
   return w < h && pc->Format == DXGI_FORMAT_B8G8R8A8_UNORM && pc->SampleDesc.Count <= 1 && pc->MipLevels == 1 &&
          pc->ArraySize == 1 && w == MIN2(pd->ModeDesc.Width, pd->ModeDesc.Height) && h == MAX2(pd->ModeDesc.Width, pd->ModeDesc.Height);
}

static bool
mw_allocate(Device *dev, const D3D10DDIARG_CREATERESOURCE *pc, D3D10DDI_HRTRESOURCE hRT, Resource *r, UINT size,
            const char *what)
{
   const DXGI_DDI_PRIMARY_DESC *pd = pc->pPrimaryDesc;
   const bool own = pd && mw_own_picture(pc);
   const UINT w = pc->pMipInfoList[0].TexelWidth, h = pc->pMipInfoList[0].TexelHeight;
   MwCosAllocationExchange ex;
   memset(&ex, 0, sizeof(ex));
   ex.m_magic = 'caex';
   ex.m_resourceDimension = pc->ResourceDimension;
   ex.m_mip0Info = pc->pMipInfoList[0];
   ex.m_mip0Info.PhysicalWidth = w;
   ex.m_mip0Info.PhysicalHeight = h;
   ex.m_mip0Info.PhysicalDepth = 1;
   ex.m_usage = pc->Usage;
   ex.m_bindFlags = pc->BindFlags;
   ex.m_mapFlags = pc->MapFlags;
   ex.m_miscFlags = pc->MiscFlags;
   ex.m_format = pc->Format;
   ex.m_sampleDesc = pc->SampleDesc;
   ex.m_mipLevels = pc->MipLevels;
   ex.m_arraySize = pc->ArraySize;
   ex.m_isPrimary = pd != NULL && !own;
   if (pd)
      ex.m_primaryDesc = *pd;
   if (own)
      ex.m_primaryDesc.DriverFlags = MW_SCAN_MARK;
   ex.m_hwWidthPixels = w;
   ex.m_hwHeightPixels = h;
   ex.m_hwSizeBytes = size;
   ex.m_shared = (pc->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
   ex.m_cpuVisible = true;
   ex.m_dataSize = size;

   D3DDDI_ALLOCATIONINFO2 ai;
   memset(&ai, 0, sizeof(ai));
   ai.pPrivateDriverData = &ex;
   ai.PrivateDriverDataSize = sizeof(ex);
   if (pd) {
      ai.VidPnSourceId = pd->VidPnSourceId;
      ai.Flags.Primary = 1;
   }

   D3DDDICB_ALLOCATE al;
   memset(&al, 0, sizeof(al));
   al.hResource = hRT.handle;
   al.NumAllocations = 1;
   al.pAllocationInfo2 = &ai;
   HRESULT hr = dev->KTCallbacks.pfnAllocateCb(dev->hDevice, &al);
   mw_log("%s %ux%u format %u misc %x: allocate %u bytes: %08lx, allocation %x", what, w, h, (unsigned)pc->Format,
          (unsigned)pc->MiscFlags, size, (unsigned long)hr, (unsigned)ai.hAllocation);
   if (FAILED(hr))
      return false;
   r->mw_alloc = ai.hAllocation;
   r->mw_kmResource = al.hKMResource;
   r->mw_hRT = hRT.handle;
   mw_resident_locked(dev, r);
   return true;
}

#include "util/format/u_format.h"
#include "util/box.h"

#define MW_SHARED_MAX   256
#define MW_SHARED_MAGIC 0x6873776du

struct mw_shared_hdr {
   UINT32 magic;
   UINT32 pad;
   volatile LONG64 gen;
};

struct mw_shared {
   struct pipe_resource *res;
   Device *dev;
   uint8_t *cpu;
   UINT pitch, rows;
   bool creator;
   LONG64 seen;
   D3DKMT_HANDLE alloc;
   Resource *r;
   bool written;
   bool direct;
};

static SRWLOCK g_mw_sh_lock = SRWLOCK_INIT;
static mw_shared g_mw_sh[MW_SHARED_MAX];
static volatile LONG g_mw_sh_opened;
static volatile LONG g_mw_sh_count;

static size_t
mw_shared_data_size(enum pipe_format f, unsigned w, unsigned h, UINT *pitch, UINT *rows)
{
   *pitch = util_format_get_stride(f, w);
   if (util_format_get_blocksize(f) == 4)
      *pitch = (*pitch + 7) & ~7u;
   *rows = util_format_get_nblocksy(f, h);
   return ((size_t)*pitch * *rows + 0xfff) & ~(size_t)0xfff;
}

static mw_shared_hdr *
mw_shared_header(const mw_shared *s)
{
   return (mw_shared_hdr *)(s->cpu + (((size_t)s->pitch * s->rows + 0xfff) & ~(size_t)0xfff));
}

static void
mw_shared_add(Device *dev, Resource *r, bool creator, bool direct)
{
   UINT pitch, rows;
   mw_shared_data_size(r->resource->format, r->resource->width0, r->resource->height0, &pitch, &rows);
   AcquireSRWLockExclusive(&g_mw_sh_lock);
   for (int i = 0; i < MW_SHARED_MAX; i++)
      if (!g_mw_sh[i].res) {
         g_mw_sh[i].res = r->resource;
         g_mw_sh[i].dev = dev;
         g_mw_sh[i].cpu = r->mw_cpu;
         g_mw_sh[i].pitch = pitch;
         g_mw_sh[i].rows = rows;
         g_mw_sh[i].creator = creator;
         g_mw_sh[i].seen = -1;
         g_mw_sh[i].alloc = r->mw_alloc;
         g_mw_sh[i].r = r;
         g_mw_sh[i].written = false;
         g_mw_sh[i].direct = direct;
         if (!creator)
            InterlockedIncrement(&g_mw_sh_opened);
         InterlockedIncrement(&g_mw_sh_count);
         break;
      }
   ReleaseSRWLockExclusive(&g_mw_sh_lock);
}

static void
mw_shared_remove(struct pipe_resource *res)
{
   if (!res)
      return;
   AcquireSRWLockExclusive(&g_mw_sh_lock);
   for (int i = 0; i < MW_SHARED_MAX; i++)
      if (g_mw_sh[i].res == res) {
         if (!g_mw_sh[i].creator)
            InterlockedDecrement(&g_mw_sh_opened);
         InterlockedDecrement(&g_mw_sh_count);
         memset(&g_mw_sh[i], 0, sizeof(g_mw_sh[i]));
      }
   ReleaseSRWLockExclusive(&g_mw_sh_lock);
}

static LONG64
mw_shared_next(mw_shared_hdr *hd)
{
   MemoryBarrier();
   hd->magic = MW_SHARED_MAGIC;
   const LONG64 g = hd->gen + 1;
   hd->gen = g;
   MemoryBarrier();
   return g;
}

static bool mw_shared_cpu(Device *dev, mw_shared *s);

static void
mw_shared_publish(Device *dev, bool drew)
{
   struct pipe_context *pipe = dev->pipe;
   AcquireSRWLockExclusive(&g_mw_sh_lock);
   for (int i = 0; i < MW_SHARED_MAX; i++) {
      mw_shared *s = &g_mw_sh[i];
      if (!s->res || s->dev != dev || s->direct || !(s->creator ? drew : s->written))
         continue;
      s->written = false;
      if (!mw_shared_cpu(dev, s))
         continue;
      struct pipe_transfer *t = NULL;
      const uint8_t *map = (const uint8_t *)pipe_texture_map(pipe, s->res, 0, 0, PIPE_MAP_READ, 0, 0,
                                                             s->res->width0, s->res->height0, &t);
      if (!map) {
         MW_LOG_FIRST(4, "shared: map for publishing failed");
         continue;
      }
      const size_t n = t->stride < s->pitch ? t->stride : s->pitch;
      for (UINT y = 0; y < s->rows; y++)
         memcpy(s->cpu + (size_t)y * s->pitch, map + (size_t)y * t->stride, n);
      pipe_texture_unmap(pipe, t);
      mw_shared_hdr *hd = mw_shared_header(s);
      LONG64 g = mw_shared_next(hd);
      s->seen = g;
      MW_LOG_FIRST(6, "shared: %s published %ux%u, generation %lld", s->creator ? "creator" : "opener",
                   s->res->width0, s->res->height0, (long long)g);
   }
   ReleaseSRWLockExclusive(&g_mw_sh_lock);
}

static void
mw_shared_bump(struct pipe_resource *res)
{
   AcquireSRWLockExclusive(&g_mw_sh_lock);
   for (int i = 0; i < MW_SHARED_MAX; i++)
      if (g_mw_sh[i].res == res && g_mw_sh[i].creator && g_mw_sh[i].cpu) {
         mw_shared_hdr *hd = mw_shared_header(&g_mw_sh[i]);
         LONG64 g = mw_shared_next(hd);
         MW_LOG_FIRST(6, "shared: presented %ux%u, generation %lld", res->width0, res->height0, (long long)g);
      }
   ReleaseSRWLockExclusive(&g_mw_sh_lock);
}

static bool
mw_shared_cpu(Device *dev, mw_shared *s)
{
   if (s->cpu)
      return true;
   if (!s->alloc || !s->r)
      return false;
   mw_resident_locked(dev, s->r);
   MW_LOG_FIRST(10, "shared: opened allocation %x resident and locked at first use: %p", (unsigned)s->alloc,
                s->r->mw_cpu);
   if (!s->r->mw_cpu) {
      s->alloc = 0;
      return false;
   }
   s->cpu = s->r->mw_cpu;
   return true;
}

static void
mw_shared_refresh(Device *dev)
{
   if (!g_mw_sh_count)
      return;
   AcquireSRWLockExclusive(&g_mw_sh_lock);
   for (int i = 0; i < MW_SHARED_MAX; i++) {
      mw_shared *s = &g_mw_sh[i];
      if (!s->res || s->dev != dev || s->direct || !mw_shared_cpu(dev, s))
         continue;
      mw_shared_hdr *hd = mw_shared_header(s);
      LONG64 g = hd->gen;
      if (hd->magic != MW_SHARED_MAGIC || g == s->seen)
         continue;
      struct pipe_box box;
      u_box_2d(0, 0, s->res->width0, s->res->height0, &box);
      dev->pipe->texture_subdata(dev->pipe, s->res, 0, PIPE_MAP_WRITE, &box, s->cpu, s->pitch, 0);
      s->seen = g;
      MW_LOG_FIRST(6, "shared: %s uploaded %ux%u, generation %lld", s->creator ? "creator" : "opener",
                   s->res->width0, s->res->height0, (long long)g);
   }
   ReleaseSRWLockExclusive(&g_mw_sh_lock);
}

static void
mw_mark_written_res(D3D10DDI_HRESOURCE h)
{
   Resource *r = CastResource(h);
   if (!g_mw_sh_opened || !r || !r->resource || !r->mw_opened)
      return;
   AcquireSRWLockExclusive(&g_mw_sh_lock);
   for (int i = 0; i < MW_SHARED_MAX; i++)
      if (g_mw_sh[i].res == r->resource)
         g_mw_sh[i].written = true;
   ReleaseSRWLockExclusive(&g_mw_sh_lock);
}
template <typename T> static void mw_mark_written_res(T) {}
static void mw_mark_written() {}
template <typename T, typename... R> static void mw_mark_written(T first, R...) { mw_mark_written_res(first); }

#include "util/os_time.h"
static void
mw_finish(Device *dev)
{
   struct pipe_fence_handle *fence = NULL;
   dev->pipe->flush(dev->pipe, &fence, 0);
   if (fence) {
      dev->pipe->screen->fence_finish(dev->pipe->screen, NULL, fence, OS_TIMEOUT_INFINITE);
      dev->pipe->screen->fence_reference(dev->pipe->screen, &fence, NULL);
   }
}

static void
mw_xfer_wait(Device *dev)
{
   static int on = -1;
   if (on < 0) on = getenv("MW_XFER_WAIT") != NULL;
   if (on)
      mw_finish(dev);
}

static bool
mw_shares_direct(Device *dev)
{
   bool yes = false;
   if (!g_mw_sh_count)
      return false;
   AcquireSRWLockShared(&g_mw_sh_lock);
   for (int i = 0; i < MW_SHARED_MAX && !yes; i++)
      yes = g_mw_sh[i].res && g_mw_sh[i].dev == dev && g_mw_sh[i].direct && g_mw_sh[i].creator;
   ReleaseSRWLockShared(&g_mw_sh_lock);
   return yes;
}

static HRESULT
mw_present_context(Device *dev)
{
   if (dev->mw_context)
      return S_OK;
   D3DDDICB_CREATECONTEXTVIRTUAL cc;
   memset(&cc, 0, sizeof(cc));
   cc.NodeOrdinal = 0;
   cc.EngineAffinity = 1;
   HRESULT hr = dev->KTCallbacks.pfnCreateContextVirtualCb ?
                dev->KTCallbacks.pfnCreateContextVirtualCb(dev->hDevice, &cc) : E_NOTIMPL;
   mw_log("present context: %08lx", (unsigned long)hr);
   if (SUCCEEDED(hr))
      dev->mw_context = cc.hContext;
   return hr;
}

static void
mw_runtime_cleanup(Device *dev)
{
   const UINT64 now = GetTickCount64();
   if (dev->mw_cleaned == now || dev->mw_noclean)
      return;
   dev->mw_cleaned = now;
   if (!dev->KTCallbacks.pfnRenderCb || FAILED(mw_present_context(dev))) {
      dev->mw_noclean = true;
      return;
   }
   D3DDDICB_RENDER rc;
   memset(&rc, 0, sizeof(rc));
   rc.hContext = dev->mw_context;
   HRESULT hr = dev->KTCallbacks.pfnRenderCb(dev->hDevice, &rc);
   if (FAILED(hr)) {
      MW_LOG_FIRST(4, "runtime clean-up: %08lx", (unsigned long)hr);
      dev->mw_noclean = true;
   }
}

template <typename... A> static bool mw_edge_copy(Device *, A...) { return false; }
static bool
mw_edge_copy(Device *dev, D3D10DDI_HRESOURCE hDst, UINT dstSub, UINT, UINT, UINT, D3D10DDI_HRESOURCE hSrc, UINT srcSub, const D3D10_DDI_BOX *box)
{
   static int on = -1;
   if (on < 0) {
      DWORD v = 0, n = sizeof(v);
      if (RegGetValueA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services\\gpu", "MwEdges", RRF_RT_REG_DWORD, NULL, &v, &n))
         v = 0;
      on = mw_is_dwm() && v != 1;
   }
   Resource *dst = CastResource(hDst), *src = CastResource(hSrc);
   if (!on || !dst || dst->buffer || !dst->resource)
      return false;
   struct pipe_resource *d = dst->resource;
   const bool line = box && src && !src->buffer && src->resource && !dstSub && !srcSub && box->right > box->left && box->bottom > box->top &&
                     (box->right - box->left == 1 || box->bottom - box->top == 1) && (src->resource->bind & PIPE_BIND_RENDER_TARGET) &&
                     (d->width0 == 7 || d->height0 == 7) && d->width0 != d->height0 && (d->bind & PIPE_BIND_SAMPLER_VIEW) && !d->last_level && d->array_size <= 1 &&
                     src->resource->width0 * src->resource->height0 >= 65536;
   if (!line || !dev->pipe->clear_texture) {
      dst->mw_empty = false;
      return false;
   }
   if (!dst->mw_empty) {
      static const uint32_t zero[4] = { 0, 0, 0, 0 };
      struct pipe_box all;
      u_box_2d(0, 0, d->width0, d->height0, &all);
      dev->pipe->clear_texture(dev->pipe, d, 0, &all, zero);
      dst->mw_empty = true;
      MW_LOG_FIRST(8, "edge texture %ux%u format %u, line %ldx%ld", d->width0, d->height0, (unsigned)d->format,
                   (long)(box->right - box->left), (long)(box->bottom - box->top));
   }
   return true;
}

template <int K, typename F> struct mw_wrap;
template <int K, typename... A> struct mw_wrap<K, void (APIENTRY *)(D3D10DDI_HDEVICE, A...)> {
   static void (APIENTRY *orig)(D3D10DDI_HDEVICE, A...);
   static void APIENTRY call(D3D10DDI_HDEVICE h, A... a)
   {
      Device *dev = CastDevice(h);
      if (K == 6 && mw_edge_copy(dev, a...))
         return;
      mw_shared_refresh(dev);
      dev->mw_dirty = (K == 5 || K == 6 || K == 8 || K == 9) ? 2 : dev->mw_dirty ? dev->mw_dirty : 1;
      if (K == 5 || K == 6 || K == 8)
         mw_mark_written(a...);
      orig(h, a...);
      if (K == 5 || K == 6 || K == 8 || K == 9)
         mw_xfer_wait(dev);
      mw_runtime_cleanup(dev);
   }
};
template <int K, typename... A>
void (APIENTRY *mw_wrap<K, void (APIENTRY *)(D3D10DDI_HDEVICE, A...)>::orig)(D3D10DDI_HDEVICE, A...);

#define MW_VIEWS_MAX 512
static struct { Device *dev; Resource *r; struct pipe_surface **surf; struct pipe_sampler_view **sv; } g_mw_views[MW_VIEWS_MAX];
static volatile LONG g_mw_nviews, g_mw_viewslost;
static SRWLOCK g_mw_views_lock = SRWLOCK_INIT;

void
mw_view_add(Device *dev, Resource *r, struct pipe_surface **surf, struct pipe_sampler_view **sv)
{
   if (!r || !(r->mw_primary || (r->mw_direct && !r->mw_opened)))
      return;
   int i;
   AcquireSRWLockExclusive(&g_mw_views_lock);
   for (i = 0; i < MW_VIEWS_MAX && g_mw_views[i].dev; i++)
      ;
   if (i < MW_VIEWS_MAX) {
      g_mw_views[i].dev = dev;
      g_mw_views[i].r = r;
      g_mw_views[i].surf = surf;
      g_mw_views[i].sv = sv;
      InterlockedIncrement(&g_mw_nviews);
   } else {
      InterlockedExchange(&g_mw_viewslost, 1);
   }
   ReleaseSRWLockExclusive(&g_mw_views_lock);
}

void
mw_view_remove(void *slot)
{
   if (!g_mw_nviews)
      return;
   AcquireSRWLockExclusive(&g_mw_views_lock);
   for (int i = 0; i < MW_VIEWS_MAX; i++)
      if (g_mw_views[i].dev && (g_mw_views[i].surf == slot || g_mw_views[i].sv == slot)) {
         memset(&g_mw_views[i], 0, sizeof(g_mw_views[i]));
         InterlockedDecrement(&g_mw_nviews);
      }
   ReleaseSRWLockExclusive(&g_mw_views_lock);
}

static void
mw_views_follow(Device *dev, Resource *r)
{
   struct pipe_context *pipe = dev->pipe;
   bool fb = false;
   AcquireSRWLockExclusive(&g_mw_views_lock);
   for (int i = 0; i < MW_VIEWS_MAX; i++) {
      if (g_mw_views[i].r != r || g_mw_views[i].dev != dev)
         continue;
      if (g_mw_views[i].surf && *g_mw_views[i].surf) {
         struct pipe_surface *was = *g_mw_views[i].surf, desc;
         memset(&desc, 0, sizeof(desc));
         desc.format = was->format;
         desc.u = was->u;
         struct pipe_surface *now = pipe->create_surface(pipe, r->resource, &desc);
         for (unsigned k = 0; k < PIPE_MAX_COLOR_BUFS; k++)
            if (dev->fb.cbufs[k] == was) {
               pipe_surface_reference(&dev->fb.cbufs[k], now);
               fb = true;
            }
         pipe_surface_reference(g_mw_views[i].surf, NULL);
         *g_mw_views[i].surf = now;
      }
      if (g_mw_views[i].sv && *g_mw_views[i].sv) {
         struct pipe_sampler_view *was = *g_mw_views[i].sv, desc = *was;
         desc.texture = NULL;
         struct pipe_sampler_view *now = pipe->create_sampler_view(pipe, r->resource, &desc);
         for (unsigned st = 0; st < PIPE_SHADER_TYPES; st++) {
            bool bound = false;
            for (unsigned k = 0; k < 32; k++)
               if (dev->sampler_views[st][k] == was) {
                  dev->sampler_views[st][k] = now;
                  bound = true;
               }
            if (bound)
               pipe->set_sampler_views(pipe, (enum pipe_shader_type)st, 0, 32, 0, false, dev->sampler_views[st]);
         }
         pipe_sampler_view_reference(g_mw_views[i].sv, NULL);
         *g_mw_views[i].sv = now;
      }
   }
   ReleaseSRWLockExclusive(&g_mw_views_lock);
   if (fb)
      pipe->set_framebuffer_state(pipe, &dev->fb);
}

static void (APIENTRY *mw_rtv_orig)(D3D10DDI_HDEVICE, const D3D10DDIARG_CREATERENDERTARGETVIEW *, D3D10DDI_HRENDERTARGETVIEW,
                                    D3D10DDI_HRTRENDERTARGETVIEW);
static void (APIENTRY *mw_rtv_gone_orig)(D3D10DDI_HDEVICE, D3D10DDI_HRENDERTARGETVIEW);
static void APIENTRY
mw_rtv(D3D10DDI_HDEVICE h, const D3D10DDIARG_CREATERENDERTARGETVIEW *a, D3D10DDI_HRENDERTARGETVIEW v, D3D10DDI_HRTRENDERTARGETVIEW rt)
{
   mw_rtv_orig(h, a, v, rt);
   mw_view_add(CastDevice(h), CastResource(a->hDrvResource), &CastRenderTargetView(v)->surface, NULL);
}
static void APIENTRY
mw_rtv_gone(D3D10DDI_HDEVICE h, D3D10DDI_HRENDERTARGETVIEW v)
{
   mw_view_remove(&CastRenderTargetView(v)->surface);
   mw_rtv_gone_orig(h, v);
}

static void mw_blt_surfaces_gone(Device *dev);
static void (APIENTRY *mw_destroy_orig)(D3D10DDI_HDEVICE);
static void APIENTRY
mw_destroy(D3D10DDI_HDEVICE h)
{
   mw_blt_surfaces_gone(CastDevice(h));
   mw_destroy_orig(h);
}

static void (APIENTRY *mw_query_end_orig)(D3D10DDI_HDEVICE, D3D10DDI_HQUERY);
static void APIENTRY
mw_query_end(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY q)
{
   mw_query_end_orig(h, q);
   mw_runtime_cleanup(CastDevice(h));
}

static void (APIENTRY *mw_flush_orig)(D3D10DDI_HDEVICE);
static void APIENTRY
mw_flush(D3D10DDI_HDEVICE h)
{
   Device *dev = CastDevice(h);
   const int dirty = dev->mw_dirty;
   if (dirty) {
      dev->mw_dirty = 0;
      mw_shared_publish(dev, true);
   } else if (g_mw_sh_opened) {
      mw_shared_publish(dev, false);
   }
   mw_flush_orig(h);
   if (dirty == 2 && mw_shares_direct(dev))
      mw_finish(dev);
}

#define MW_WRAP(K, field) do { typedef mw_wrap<K, decltype(f->field)> W; W::orig = f->field; f->field = W::call; } while (0)

void
mw_hook_device_funcs(D3D10DDI_DEVICEFUNCS *f)
{
   MW_WRAP(0, pfnDraw);
   MW_WRAP(1, pfnDrawIndexed);
   MW_WRAP(2, pfnDrawInstanced);
   MW_WRAP(3, pfnDrawIndexedInstanced);
   MW_WRAP(4, pfnDrawAuto);
   MW_WRAP(5, pfnResourceCopy);
   MW_WRAP(6, pfnResourceCopyRegion);
   MW_WRAP(7, pfnClearRenderTargetView);
   MW_WRAP(8, pfnResourceUpdateSubresourceUP);
   MW_WRAP(9, pfnResourceUnmap);
   mw_rtv_orig = f->pfnCreateRenderTargetView;
   f->pfnCreateRenderTargetView = mw_rtv;
   mw_rtv_gone_orig = f->pfnDestroyRenderTargetView;
   f->pfnDestroyRenderTargetView = mw_rtv_gone;
   mw_flush_orig = f->pfnFlush;
   f->pfnFlush = mw_flush;
   mw_query_end_orig = f->pfnQueryEnd;
   f->pfnQueryEnd = mw_query_end;
   mw_destroy_orig = f->pfnDestroyDevice;
   f->pfnDestroyDevice = mw_destroy;
}

typedef int (*mw_pfn_host_register)(UINT32, UINT32, volatile UINT64 *, void *, UINT64);
typedef void (*mw_pfn_host_unregister)(void *);
static mw_pfn_host_register mw_host_register;
static mw_pfn_host_unregister mw_host_unregister;

static HMODULE
mw_vk_module(void)
{
   HMODULE m = GetModuleHandleA("pvr_vk.dll");
   return m ? m : GetModuleHandleA("pvr_vkx.dll");
}

static bool
mw_host_import(void)
{
   if (!mw_host_register) {
      HMODULE m = mw_vk_module();
      mw_host_unregister = m ? (mw_pfn_host_unregister)GetProcAddress(m, "pvr_vk_host_unregister") : NULL;
      mw_host_register = m && mw_host_unregister ? (mw_pfn_host_register)GetProcAddress(m, "pvr_vk_host_register") : NULL;
      if (!mw_host_register)
         MW_LOG_FIRST(2, "pvr_vk.dll has no host imports: copies");
   }
   return mw_host_register != NULL;
}

static bool
mw_shared_direct(Device *dev, Resource *r, UINT pitch, size_t size, bool copy_old)
{
   struct pipe_context *pipe = dev->pipe;
   struct pipe_screen *screen = pipe->screen;
   struct pipe_resource *old = r->resource;
   if (getenv("MW_SHARED_COPY") || !screen->resource_from_user_memory || !screen->resource_get_param || !old ||
       !r->mw_alloc || !mw_paging_queue(dev) || old->target != PIPE_TEXTURE_2D || old->last_level ||
       old->array_size > 1 || old->nr_samples > 1)
      return false;
   if (!mw_host_import())
      return false;
   static LONG stderr_once;
   if (!InterlockedExchange(&stderr_once, 1) && GetFileAttributesA("C:\\mwgpu\\logs") != INVALID_FILE_ATTRIBUTES) {
      char path[MAX_PATH], exe[MAX_PATH] = "", *b;
      GetModuleFileNameA(NULL, exe, sizeof(exe));
      b = strrchr(exe, '\\');
      snprintf(path, sizeof(path), "C:\\mwgpu\\logs\\umd-stderr-%s-%lu.log", b ? b + 1 : exe, GetCurrentProcessId());
      if (freopen(path, "a", stderr))
         setvbuf(stderr, NULL, _IONBF, 0);
   }
   void *key = r->mw_cpu;
   if (!key)
      key = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
   if (!key || mw_host_register(r->mw_alloc, dev->mw_pagingQueue, dev->mw_pagingFence, key, size)) {
      if (key && key != r->mw_cpu)
         VirtualFree(key, 0, MEM_RELEASE);
      return false;
   }
   struct pipe_resource templ = *old;
   templ.next = NULL;
   templ.bind = (templ.bind | PIPE_BIND_LINEAR) & ~PIPE_BIND_SHARED;
   struct pipe_resource *n = screen->resource_from_user_memory(screen, &templ, key);
   if (!n) {
      unsigned was = templ.bind;
      templ.bind &= PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_RENDER_TARGET | PIPE_BIND_LINEAR;
      n = screen->resource_from_user_memory(screen, &templ, key);
      MW_LOG_FIRST(10, "shared: direct %ux%u bind %x refused, as %x: %s", old->width0, old->height0, was, templ.bind,
                   n ? "ok" : "failed too");
   }
   uint64_t stride = 0;
   if (n && (!screen->resource_get_param(screen, pipe, n, 0, 0, 0, PIPE_RESOURCE_PARAM_STRIDE, 0, &stride) || stride != pitch)) {
      MW_LOG_FIRST(10, "shared: direct %ux%u has pitch %llu, not %u: copies", old->width0, old->height0,
                   (unsigned long long)stride, pitch);
      pipe_resource_reference(&n, NULL);
   }
   if (!n) {
      MW_LOG_FIRST(10, "shared: direct %ux%u format %u failed: copies", old->width0, old->height0, (unsigned)old->format);
      mw_host_unregister(key);
      if (key != r->mw_cpu)
         VirtualFree(key, 0, MEM_RELEASE);
      return false;
   }
   if (copy_old) {
      struct pipe_box box;
      u_box_2d(0, 0, old->width0, old->height0, &box);
      pipe->resource_copy_region(pipe, n, 0, 0, 0, 0, old, 0, &box);
   }
   r->resource = n;
   pipe_resource_reference(&old, NULL);
   r->mw_direct = true;
   r->mw_hostkey = key;
   MW_LOG_FIRST(20, "shared: %ux%u direct in allocation %x at %p%s", n->width0, n->height0, (unsigned)r->mw_alloc, key,
                key == r->mw_cpu ? "" : " (GPU only)");
   return true;
}

static struct pipe_resource *
mw_scan_target(Device *dev, Resource *r, struct pipe_resource *src)
{
   struct pipe_screen *screen = dev->pipe->screen;
   if (r->mw_scan)
      return r->mw_scan;
   const bool blt = !r->resource;
   if (r->mw_noscan || (!r->mw_primary && !blt) || !r->mw_cpu)
      return NULL;
   r->mw_noscan = true;
   if ((!blt && ((src->format != PIPE_FORMAT_B8G8R8A8_UNORM && src->format != PIPE_FORMAT_B8G8R8X8_UNORM) ||
                 src->nr_samples > 1)) ||
       src->target != PIPE_TEXTURE_2D || src->width0 * 4 != r->mw_pitch || getenv("MW_SCAN_CPU") ||
       !screen->resource_from_user_memory || !screen->resource_get_param || !mw_paging_queue(dev) || !mw_host_import())
      return NULL;
   const size_t size = (((size_t)r->mw_pitch * src->height0 + 0xfff) & ~(size_t)0xfff) + 0x1000;
   if (mw_host_register(r->mw_alloc, dev->mw_pagingQueue, dev->mw_pagingFence, r->mw_cpu, size))
      return NULL;
   struct pipe_resource templ = *src;
   templ.next = NULL;
   templ.last_level = 0;
   templ.bind = PIPE_BIND_LINEAR | PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
   if (blt) {
      templ.format = PIPE_FORMAT_B8G8R8A8_UNORM;
      templ.nr_samples = templ.nr_storage_samples = 0;
      templ.array_size = 1;
   }
   struct pipe_resource *n = screen->resource_from_user_memory(screen, &templ, r->mw_cpu);
   uint64_t stride = 0;
   if (n && (!screen->resource_get_param(screen, dev->pipe, n, 0, 0, 0, PIPE_RESOURCE_PARAM_STRIDE, 0, &stride) ||
             stride != r->mw_pitch))
      pipe_resource_reference(&n, NULL);
   MW_LOG_FIRST(10, "primary %ux%u allocation %x: %s (pitch %llu)", src->width0, src->height0, (unsigned)r->mw_alloc,
                n ? "the GPU copies into it" : "no GPU copies", (unsigned long long)stride);
   if (!n) {
      mw_host_unregister(r->mw_cpu);
      return NULL;
   }
   r->mw_scan = n;
   return n;
}

void APIENTRY
CreateResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATERESOURCE *pCreateResource,
               D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRTResource)
{
   mw_veh_install();
   MW_LOG_FIRST(1, "first resource (%s)", CastDevice(hDevice)->pipe->screen->get_name(CastDevice(hDevice)->pipe->screen));
   CreateResource_orig(hDevice, pCreateResource, hResource, hRTResource);

   const DXGI_DDI_PRIMARY_DESC *pd = pCreateResource->pPrimaryDesc;
   Resource *r = CastResource(hResource);
   Device *dev = CastDevice(hDevice);
   if (!r->resource)
      return;

   D3D10DDIARG_CREATERESOURCE plain;
   if (pd) {
      const bool own = mw_own_picture(pCreateResource);
      MW_LOG_FIRST(12, "primary description: %ux%u format %u flags %x misc %x bind %x, mode %ux%u rotation %u%s",
                   pCreateResource->pMipInfoList[0].TexelWidth, pCreateResource->pMipInfoList[0].TexelHeight,
                   (unsigned)pCreateResource->Format, (unsigned)pd->Flags, (unsigned)pCreateResource->MiscFlags,
                   (unsigned)pCreateResource->BindFlags, (unsigned)pd->ModeDesc.Width, (unsigned)pd->ModeDesc.Height,
                   (unsigned)pd->ModeDesc.Rotation, own ? ": can go to the panel" : "");
      if (!own && (pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED)) {
         if (pd->Flags & DXGI_DDI_PRIMARY_OPTIONAL)
            pCreateResource->pPrimaryDesc->DriverFlags |= DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT;
         plain = *pCreateResource;
         plain.pPrimaryDesc = NULL;
         pCreateResource = &plain;
      }
      if (own || !pCreateResource->pPrimaryDesc)
         pd = NULL;
   }

   if (pd) {
      const UINT w = pCreateResource->pMipInfoList[0].TexelWidth, h = pCreateResource->pMipInfoList[0].TexelHeight;
      const UINT pitch = w * 4;
      if (mw_allocate(dev, pCreateResource, hRTResource, r, ((pitch * h + 0xfff) & ~0xfffu) + 0x1000, "primary")) {
         r->mw_pitch = pitch;
         r->mw_primary = true;
         if (!getenv("MW_PRIMARY_COPY"))
            mw_shared_direct(dev, r, pitch, (((size_t)pitch * h + 0xfff) & ~(size_t)0xfff) + 0x1000,
                             pCreateResource->pInitialDataUP != NULL);
      }
      return;
   }

   if ((pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) && !r->buffer) {
      UINT pitch, rows;
      size_t data = mw_shared_data_size(r->resource->format, r->resource->width0, r->resource->height0, &pitch, &rows);
      if (mw_allocate(dev, pCreateResource, hRTResource, r, (UINT)(data + 0x1000), "shared") && r->mw_cpu) {
         r->mw_pitch = pitch;
         mw_shared_hdr *hd = (mw_shared_hdr *)(r->mw_cpu + data);
         hd->magic = MW_SHARED_MAGIC;
         hd->gen = 0;
         bool direct = mw_shared_direct(dev, r, pitch, data + 0x1000, pCreateResource->pInitialDataUP != NULL);
         mw_shared_add(dev, r, true, direct);
      }
   }
}

void APIENTRY
OpenResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *pOpen, D3D10DDI_HRESOURCE hResource,
             D3D10DDI_HRTRESOURCE hRTResource)
{
   const D3DDDI_OPENALLOCATIONINFO *a = pOpen->NumAllocations ? pOpen->pOpenAllocationInfo : NULL;
   const MwCosAllocationExchange *ex = a && a->PrivateDriverDataSize == sizeof(MwCosAllocationExchange) ?
                                       (const MwCosAllocationExchange *)a->pPrivateDriverData : NULL;
   if (!ex || ex->m_magic != 'caex' || ex->m_isPrimary || !ex->m_shared) {
      mw_log("OpenResource: %u allocations, %u bytes private: not a shared texture of ours",
             (unsigned)pOpen->NumAllocations, a ? (unsigned)a->PrivateDriverDataSize : 0u);
      OpenResource_orig(hDevice, pOpen, hResource, hRTResource);
      return;
   }
   D3D10DDI_MIPINFO mip = ex->m_mip0Info;
   D3D10DDIARG_CREATERESOURCE cr;
   memset(&cr, 0, sizeof(cr));
   cr.pMipInfoList = &mip;
   cr.ResourceDimension = ex->m_resourceDimension;
   cr.Usage = ex->m_usage;
   cr.BindFlags = ex->m_bindFlags;
   cr.MapFlags = ex->m_mapFlags;
   cr.MiscFlags = ex->m_miscFlags & ~(UINT)D3D10_DDI_RESOURCE_MISC_SHARED;
   cr.Format = ex->m_format;
   cr.SampleDesc = ex->m_sampleDesc;
   cr.MipLevels = ex->m_mipLevels;
   cr.ArraySize = ex->m_arraySize;
   CreateResource_orig(hDevice, &cr, hResource, hRTResource);

   Resource *r = CastResource(hResource);
   Device *dev = CastDevice(hDevice);
   r->mw_opened = true;
   r->mw_own = ex->m_primaryDesc.DriverFlags == MW_SCAN_MARK;
   r->mw_hRT = hRTResource.handle;
   r->mw_alloc = a->hAllocation;
   MW_LOG_FIRST(40, "OpenResource: %ux%u format %u bind %x misc %x, allocation %x, cpu %p", mip.TexelWidth, mip.TexelHeight,
                (unsigned)cr.Format, (unsigned)cr.BindFlags, (unsigned)ex->m_miscFlags, (unsigned)a->hAllocation, r->mw_cpu);
   if (r->resource && !r->buffer) {
      bool direct = false;
      UINT pitch, rows;
      size_t data = mw_shared_data_size(r->resource->format, r->resource->width0, r->resource->height0, &pitch, &rows);
      if (!getenv("MW_SHARED_COPY")) {
         mw_resident_locked(dev, r);
         direct = mw_shared_direct(dev, r, pitch, data + 0x1000, false);
      }
      mw_shared_add(dev, r, false, direct);
   }
}

void APIENTRY
DestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
   Resource *r = CastResource(hResource);
   Device *dev = CastDevice(hDevice);
   mw_shared_remove(r->resource);
   if (((r->mw_direct && !r->mw_primary) || ((r->mw_direct || r->mw_scan) && (mw_umd_flags() & 1))) && dev->pipe) {
      struct pipe_fence_handle *fence = NULL;
      dev->pipe->flush(dev->pipe, &fence, 0);
      if (fence) {
         dev->pipe->screen->fence_finish(dev->pipe->screen, NULL, fence, 500000000ull);
         dev->pipe->screen->fence_reference(dev->pipe->screen, &fence, NULL);
      }
   }
   if (r->mw_direct && mw_host_unregister && r->mw_hostkey) {
      mw_host_unregister(r->mw_hostkey);
      if (r->mw_hostkey != r->mw_cpu)
         VirtualFree(r->mw_hostkey, 0, MEM_RELEASE);
   }
   if (r->mw_scan) {
      pipe_resource_reference(&r->mw_scan, NULL);
      mw_host_unregister(r->mw_cpu);
   }
   if (r->mw_alloc) {
      if (r->mw_cpu && dev->KTCallbacks.pfnUnlock2Cb) {
         D3DDDICB_UNLOCK2 ul;
         memset(&ul, 0, sizeof(ul));
         ul.hAllocation = r->mw_alloc;
         dev->KTCallbacks.pfnUnlock2Cb(dev->hDevice, &ul);
      }
      {
         D3DDDICB_DEALLOCATE da;
         memset(&da, 0, sizeof(da));
         if (r->mw_primary) {
            da.NumAllocations = 1;
            da.HandleList = &r->mw_alloc;
         } else {
            da.hResource = r->mw_hRT;
         }
         HRESULT hr = dev->KTCallbacks.pfnDeallocateCb(dev->hDevice, &da);
         MW_LOG_FIRST(8, "allocation %x %s: %08lx", (unsigned)r->mw_alloc, r->mw_opened ? "closed" : "freed", (unsigned long)hr);
      }
      r->mw_alloc = 0;
      r->mw_cpu = NULL;
   }
   DestroyResource_orig(hDevice, hResource);
}

HRESULT APIENTRY
_SetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE *pArgs)
{
   Device *dev = CastDevice(pArgs->hDevice);
   Resource *r = CastResource(pArgs->hResource);
   if (!r || !r->mw_alloc || !dev->KTCallbacks.pfnSetDisplayModeCb) {
      MW_LOG_FIRST(4, "SetDisplayMode without a primary allocation");
      return S_OK;
   }
   D3DDDICB_SETDISPLAYMODE sd;
   memset(&sd, 0, sizeof(sd));
   sd.hPrimaryAllocation = r->mw_alloc;
   HRESULT hr = dev->KTCallbacks.pfnSetDisplayModeCb(dev->hDevice, &sd);
   MW_LOG_FIRST(16, "SetDisplayMode allocation %x: %08lx", (unsigned)r->mw_alloc, (unsigned long)hr);
   return hr;
}

HRESULT APIENTRY _RotateResourceIdentities_orig(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *);

HRESULT APIENTRY
_RotateResourceIdentities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *pArgs)
{
   HRESULT hr = S_OK;
   const UINT n = pArgs->Resources;
   if (n <= 1)
      return hr;
   static int copies = -1;
   if (copies < 0) copies = getenv("MW_ROTATE_COPY") != NULL;
   bool primaries = true, shared = !copies;
   for (UINT i = 0; i < n; i++) {
      Resource *r = CastResource(pArgs->pResources[i]);
      primaries = primaries && r->mw_primary && !r->mw_direct && r->resource;
      shared = shared && r->mw_direct && !r->mw_opened && r->resource;
   }
   primaries = (primaries || shared) && !g_mw_viewslost;
   if (!primaries)
      hr = _RotateResourceIdentities_orig(pArgs);
   Resource *first = CastResource(pArgs->pResources[0]);
   D3DKMT_HANDLE a0 = first->mw_alloc, k0 = first->mw_kmResource;
   uint8_t *c0 = first->mw_cpu;
   UINT p0 = first->mw_pitch;
   struct pipe_resource *s0 = first->mw_scan;
   bool n0 = first->mw_noscan;
   struct pipe_resource *r0 = first->resource;
   void *h0 = first->mw_hostkey;
   for (UINT i = 0; i + 1 < n; i++) {
      Resource *d = CastResource(pArgs->pResources[i]), *s = CastResource(pArgs->pResources[i + 1]);
      d->mw_alloc = s->mw_alloc;
      d->mw_kmResource = s->mw_kmResource;
      d->mw_cpu = s->mw_cpu;
      d->mw_pitch = s->mw_pitch;
      d->mw_scan = s->mw_scan;
      d->mw_noscan = s->mw_noscan;
      if (primaries) {
         d->resource = s->resource;
         d->mw_hostkey = s->mw_hostkey;
      }
   }
   Resource *last = CastResource(pArgs->pResources[n - 1]);
   last->mw_alloc = a0;
   last->mw_kmResource = k0;
   last->mw_cpu = c0;
   last->mw_pitch = p0;
   last->mw_scan = s0;
   last->mw_noscan = n0;
   if (primaries) {
      last->resource = r0;
      last->mw_hostkey = h0;
      for (UINT i = 0; i < n; i++)
         mw_views_follow(CastDevice(pArgs->hDevice), CastResource(pArgs->pResources[i]));
      MW_LOG_FIRST(3, "%u %s rotated by their textures, %ld views", n, shared ? "swap chain buffers" : "primaries", g_mw_nviews);
   }
   return hr;
}

typedef int (*mw_pfn_open_fence)(void *);
typedef int (*mw_pfn_signal_fence)(int, UINT64);
static mw_pfn_signal_fence mw_signal_fence;

extern "C" void mw_flush_flip(struct pipe_context *, struct pipe_fence_handle **, mw_pfn_signal_fence, int, UINT64);
extern "C" void mw_fence_submitted(struct pipe_fence_handle *);

static bool
mw_flip_fence(Device *dev)
{
   if (dev->mw_flipid)
      return dev->mw_flipid > 0;
   dev->mw_flipid = -1;
   HMODULE m = mw_vk_module(), g = GetModuleHandleA("gdi32.dll");
   mw_pfn_open_fence open_fence = m ? (mw_pfn_open_fence)GetProcAddress(m, "pvr_vk_open_fence") : NULL;
   mw_signal_fence = m ? (mw_pfn_signal_fence)GetProcAddress(m, "pvr_vk_signal_fence") : NULL;
   typedef LONG (APIENTRY *share_fn)(UINT, const D3DKMT_HANDLE *, void *, DWORD, HANDLE *);
   share_fn share = g ? (share_fn)GetProcAddress(g, "D3DKMTShareObjects") : NULL;
   if (!open_fence || !mw_signal_fence || !share || !dev->KTCallbacks.pfnCreateSynchronizationObject2Cb ||
       !dev->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb)
      return false;
   D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 c;
   memset(&c, 0, sizeof(c));
   c.Info.Type = D3DDDI_MONITORED_FENCE;
   c.Info.Flags.Shared = 1;
   c.Info.Flags.NtSecuritySharing = 1;
   HRESULT hr = dev->KTCallbacks.pfnCreateSynchronizationObject2Cb(dev->hDevice, &c);
   HANDLE nt = NULL;
   LONG s = -1;
   if (SUCCEEDED(hr)) {
      struct { ULONG Length; HANDLE dir; void *name; ULONG attr; void *sd, *qos; } oa;
      memset(&oa, 0, sizeof(oa));
      oa.Length = sizeof(oa);
      s = share(1, &c.hSyncObject, &oa, GENERIC_ALL, &nt);
      if (s >= 0) {
         int id = open_fence(nt);
         CloseHandle(nt);
         if (id > 0) {
            dev->mw_flipid = id;
            dev->mw_flipfence = c.hSyncObject;
            dev->mw_flipcpu = (const volatile UINT64 *)c.Info.MonitoredFence.FenceValueCPUVirtualAddress;
         }
      }
   }
   mw_log("flip fence: %08lx, shared %08lx, id %d", (unsigned long)hr, (unsigned long)s, dev->mw_flipid);
   return dev->mw_flipid > 0;
}

static bool
mw_flip_behind(Device *dev, UINT64 v)
{
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU w;
   memset(&w, 0, sizeof(w));
   w.hContext = dev->mw_context;
   w.ObjectCount = 1;
   w.ObjectHandleArray = &dev->mw_flipfence;
   w.MonitoredFenceValueArray = &v;
   HRESULT hr = dev->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb(dev->hDevice, &w);
   if (FAILED(hr)) {
      MW_LOG_FIRST(4, "flip behind its fence: %08lx", (unsigned long)hr);
      return false;
   }
   return true;
}

static bool
mw_flip_told(Device *dev, UINT64 v)
{
   static int misses;
   struct mw_esc e;
   if (!dev->mw_flipcpu || misses > 200)
      return false;
   (void)*dev->mw_flipcpu;
   if (mw_escape(14, (ULONG_PTR)dev->mw_flipcpu, &e, v)) {
      misses = 0;
      MW_LOG_FIRST(1, "flips are shown when their fence says so");
      return true;
   }
   misses++;
   return false;
}

static HRESULT
mw_present_allocation(Device *dev, DXGI_DDI_ARG_PRESENT *pPresentData, Resource *src, Resource *target)
{
   struct pipe_context *pipe = dev->pipe;
   struct pipe_resource *to = target->mw_direct ? target->resource : mw_scan_target(dev, target, src->resource);
   if (!to && !target->resource) {
      MW_LOG_FIRST(4, "blt present surface %x has no GPU address: painted", (unsigned)target->mw_alloc);
      return E_NOTIMPL;
   }
   if (to) {
      if (!target->resource) {
         struct pipe_blit_info b;
         memset(&b, 0, sizeof(b));
         b.src.resource = src->resource;
         b.src.format = util_format_linear(src->resource->format);
         b.dst.resource = to;
         b.dst.format = to->format;
         u_box_2d(0, 0, MIN2(src->resource->width0, to->width0), MIN2(src->resource->height0, to->height0), &b.src.box);
         b.dst.box = b.src.box;
         b.mask = PIPE_MASK_RGBA;
         b.filter = PIPE_TEX_FILTER_NEAREST;
         pipe->blit(pipe, &b);
      } else if (src->resource != to) {
         struct pipe_box box;
         u_box_2d(0, 0, MIN2(src->resource->width0, to->width0), MIN2(src->resource->height0, to->height0), &box);
         pipe->resource_copy_region(pipe, to, 0, 0, 0, 0, src->resource, 0, &box);
      }
      struct pipe_fence_handle *fence = NULL;
      const bool queued = (mw_umd_flags() & 5) == 4 && target->mw_primary && dev->mw_context && mw_flip_fence(dev);
      if (queued)
         mw_flush_flip(pipe, &fence, mw_signal_fence, dev->mw_flipid, ++dev->mw_flipvalue);
      else
         pipe->flush(pipe, &fence, 0);
      if (dev->mw_lastfence) {
         mw_fence_submitted(dev->mw_lastfence);
         pipe->screen->fence_finish(pipe->screen, NULL, dev->mw_lastfence, OS_TIMEOUT_INFINITE);
         pipe->screen->fence_reference(pipe->screen, &dev->mw_lastfence, NULL);
      }
      if (fence) {
         if (queued && (mw_flip_told(dev, dev->mw_flipvalue) || mw_flip_behind(dev, dev->mw_flipvalue))) {
            dev->mw_lastfence = fence;
         } else {
            mw_fence_submitted(fence);
            pipe->screen->fence_finish(pipe->screen, NULL, fence, OS_TIMEOUT_INFINITE);
            pipe->screen->fence_reference(pipe->screen, &fence, NULL);
         }
      }
   } else {
   pipe->flush(pipe, NULL, 0);
   if (!target->mw_cpu || !mw_read_bgra(pipe, src->resource, target->mw_cpu, target->mw_pitch))
      MW_LOG_FIRST(4, "present: no copy (cpu %p)", target->mw_cpu);
   else
      mw_shared_bump(target->resource);
   }

   HRESULT hc = mw_present_context(dev);
   if (FAILED(hc))
      return hc;

   DXGIDDICB_PRESENT p;
   memset(&p, 0, sizeof(p));
   p.hSrcAllocation = target->mw_alloc;
   p.pDXGIContext = pPresentData->pDXGIContext;
   p.hContext = dev->mw_context;
   HRESULT hr = dev->pDXGIBaseCallbacks->pfnPresentCb(dev->hDevice, &p);
   if (FAILED(hr))
      MW_LOG_FIRST(16, "present allocation %x (flags %x): %08lx", (unsigned)target->mw_alloc,
                   (unsigned)pPresentData->Flags.Value, (unsigned long)hr);
   else
      MW_LOG_FIRST(2, "present allocation %x (flags %x): ok", (unsigned)target->mw_alloc,
                   (unsigned)pPresentData->Flags.Value);
   return hr;
}

#define MW_BLTSURF_MAX 16
static struct { Device *dev; HWND wnd; unsigned w, h; Resource *r; UINT64 used; } g_mw_bltsurf[MW_BLTSURF_MAX];
static SRWLOCK g_mw_bltsurf_lock = SRWLOCK_INIT;
static UINT64 g_mw_bltsurf_uses;

static void
mw_blt_surface_free(int i)
{
   Device *dev = g_mw_bltsurf[i].dev;
   Resource *r = g_mw_bltsurf[i].r;
   memset(&g_mw_bltsurf[i], 0, sizeof(g_mw_bltsurf[i]));
   if (r->mw_scan) {
      mw_finish(dev);
      pipe_resource_reference(&r->mw_scan, NULL);
      mw_host_unregister(r->mw_cpu);
   }
   if (dev->KTCallbacks.pfnUnlock2Cb) {
      D3DDDICB_UNLOCK2 ul;
      memset(&ul, 0, sizeof(ul));
      ul.hAllocation = r->mw_alloc;
      dev->KTCallbacks.pfnUnlock2Cb(dev->hDevice, &ul);
   }
   D3DDDICB_DEALLOCATE da;
   memset(&da, 0, sizeof(da));
   da.NumAllocations = 1;
   da.HandleList = &r->mw_alloc;
   HRESULT hr = dev->KTCallbacks.pfnDeallocateCb(dev->hDevice, &da);
   MW_LOG_FIRST(6, "blt present surface %x freed: %08lx", (unsigned)r->mw_alloc, (unsigned long)hr);
   free(r);
}

static Resource *
mw_blt_surface(Device *dev, HWND wnd, struct pipe_resource *res)
{
   const unsigned w = res->width0, h = res->height0;
   Resource *found = NULL;
   int slot = -1;
   AcquireSRWLockExclusive(&g_mw_bltsurf_lock);
   for (int i = 0; i < MW_BLTSURF_MAX && !found; i++) {
      if (g_mw_bltsurf[i].dev != dev || g_mw_bltsurf[i].wnd != wnd)
         continue;
      if (g_mw_bltsurf[i].w == w && g_mw_bltsurf[i].h == h) {
         found = g_mw_bltsurf[i].r;
         g_mw_bltsurf[i].used = ++g_mw_bltsurf_uses;
      } else if (wnd) {
         mw_blt_surface_free(i);
      }
   }
   if (!found) {
      for (int i = 0; i < MW_BLTSURF_MAX && slot < 0; i++)
         if (!g_mw_bltsurf[i].dev)
            slot = i;
      if (slot < 0) {
         for (int i = 0; i < MW_BLTSURF_MAX; i++)
            if (g_mw_bltsurf[i].dev == dev && (slot < 0 || g_mw_bltsurf[i].used < g_mw_bltsurf[slot].used))
               slot = i;
         if (slot >= 0)
            mw_blt_surface_free(slot);
      }
   }
   if (!found && slot >= 0) {
      Resource *r = (Resource *)calloc(1, sizeof(Resource));
      D3D10DDI_MIPINFO mip;
      memset(&mip, 0, sizeof(mip));
      mip.TexelWidth = w; mip.TexelHeight = h; mip.TexelDepth = 1;
      mip.PhysicalWidth = w; mip.PhysicalHeight = h; mip.PhysicalDepth = 1;
      D3D10DDIARG_CREATERESOURCE cr;
      memset(&cr, 0, sizeof(cr));
      cr.pMipInfoList = &mip;
      cr.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
      cr.Usage = D3D10_DDI_USAGE_DEFAULT;
      cr.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
      cr.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      cr.SampleDesc.Count = 1;
      cr.MipLevels = 1;
      cr.ArraySize = 1;
      D3D10DDI_HRTRESOURCE none;
      none.handle = NULL;
      if (r && mw_allocate(dev, &cr, none, r, ((w * 4 * h + 0xfff) & ~0xfffu) + 0x1000, "blt present surface")) {
         r->mw_pitch = w * 4;
         g_mw_bltsurf[slot].dev = dev; g_mw_bltsurf[slot].wnd = wnd;
         g_mw_bltsurf[slot].w = w; g_mw_bltsurf[slot].h = h;
         g_mw_bltsurf[slot].r = r; g_mw_bltsurf[slot].used = ++g_mw_bltsurf_uses;
         if (r->mw_cpu)
            found = r;
         else
            mw_blt_surface_free(slot);
      } else {
         free(r);
      }
   }
   ReleaseSRWLockExclusive(&g_mw_bltsurf_lock);
   return found;
}

static void
mw_blt_surfaces_gone(Device *dev)
{
   AcquireSRWLockExclusive(&g_mw_bltsurf_lock);
   for (int i = 0; i < MW_BLTSURF_MAX; i++)
      if (g_mw_bltsurf[i].dev == dev)
         mw_blt_surface_free(i);
   ReleaseSRWLockExclusive(&g_mw_bltsurf_lock);
}

static HRESULT
mw_present_frame(DXGI_DDI_ARG_PRESENT *pPresentData)
{
   LOG_ENTRYPOINT();

   struct Device *device = CastDevice(pPresentData->hDevice);
   Resource *pSrcResource = CastResource(pPresentData->hSurfaceToPresent);
   struct pipe_context *pipe = device->pipe;
   struct pipe_resource *res = pSrcResource->resource;

   if (strncmp(pipe->screen->get_name(pipe->screen), "zink", 4) != 0)
      return _Present_orig(pPresentData);

   if (mw_lost_a_job(device)) {
      mw_log("the GPU lost a job of this process to a page fault: device removed, everything is drawn again");
      struct pipe_fence_handle *fence = NULL;
      pipe->flush(pipe, &fence, 0);
      if (fence) {
         pipe->screen->fence_finish(pipe->screen, NULL, fence, 500000000ull);
         pipe->screen->fence_reference(pipe->screen, &fence, NULL);
      }
      device->UMCallbacks.pfnSetErrorCb(device->hRTCoreLayer, (HRESULT)0x88760870L);
      return (HRESULT)0x88760870L;
   }

   Resource *pDst = pPresentData->hDstResource ? CastResource(pPresentData->hDstResource) : NULL;
   if (pSrcResource->mw_alloc)
      return mw_present_allocation(device, pPresentData, pSrcResource, pSrcResource);
   if (pDst && pDst->mw_alloc)
      return mw_present_allocation(device, pPresentData, pSrcResource, pDst);

   pipe->flush(pipe, NULL, 0);

   D3DKMT_PRESENT *kp = (D3DKMT_PRESENT *)pPresentData->pDXGIContext;
   HWND hwnd = kp ? kp->hWindow : NULL;
   static int cpu = -1;
   if (cpu < 0)
      cpu = getenv("MW_BLT_CPU") != NULL;
   if (res && pPresentData->Flags.Blt && (!hwnd || !cpu)) {
      Resource *bs = mw_blt_surface(device, hwnd, res);
      if (bs) {
         MW_LOG_FIRST(4, "blt present %ux%u through a present surface (allocation %x)", res->width0, res->height0,
                      (unsigned)bs->mw_alloc);
         HRESULT hr = mw_present_allocation(device, pPresentData, pSrcResource, bs);
         if (SUCCEEDED(hr) || !hwnd)
            return hr;
      }
   }
   if (!hwnd || !res) {
      MW_LOG_FIRST(4, "present without a window or a primary (flags %x)", (unsigned)pPresentData->Flags.Value);
      return S_OK;
   }

   const unsigned w = res->width0, h = res->height0;
   static uint8_t *pixels;
   static size_t pixels_size;
   const size_t need = (size_t)w * h * 4;
   if (pixels_size < need) {
      free(pixels);
      pixels = (uint8_t *)malloc(need);
      pixels_size = pixels ? need : 0;
   }
   if (!pixels || !mw_read_bgra(pipe, res, pixels, (size_t)w * 4))
      return S_OK;

   BITMAPINFO bi;
   memset(&bi, 0, sizeof(bi));
   bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
   bi.bmiHeader.biWidth = (LONG)w;
   bi.bmiHeader.biHeight = -(LONG)h;
   bi.bmiHeader.biPlanes = 1;
   bi.bmiHeader.biBitCount = 32;
   bi.bmiHeader.biCompression = BI_RGB;
   HDC dc = GetDC(hwnd);
   if (dc) {
      RECT rc;
      GetClientRect(hwnd, &rc);
      SetStretchBltMode(dc, COLORONCOLOR);
      StretchDIBits(dc, 0, 0, rc.right - rc.left, rc.bottom - rc.top, 0, 0, w, h, pixels, &bi, DIB_RGB_COLORS, SRCCOPY);
      ReleaseDC(hwnd, dc);
   }
   return S_OK;
}

HRESULT APIENTRY
_Present(DXGI_DDI_ARG_PRESENT *pPresentData)
{
   HRESULT hr = mw_present_frame(pPresentData);
   if (SUCCEEDED(hr) && !mw_is_dwm())
      mw_pace();
   return hr;
}
