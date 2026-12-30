/* SPDX-License-Identifier: MIT */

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

struct mw_nv {
   Resource uv;
   uint8_t *mem;
   unsigned w, h, pitch, size, sub;
   bool write;
};
#define MW_DECODER_BUFFER ((DXGI_FORMAT)0x4d57)
#define MW_NV_AT ((sizeof(Resource) + 15) & ~(size_t)15)

static inline struct mw_nv *mw_nv_of(D3D10DDI_HRESOURCE r) { return (struct mw_nv *)((char *)r.pDrvPrivate + MW_NV_AT); }
static inline bool mw_is(D3D10DDI_HRESOURCE r, DXGI_FORMAT f) { return r.pDrvPrivate && CastResource(r)->Format == f; }
static inline bool mw_is_nv12(D3D10DDI_HRESOURCE r) { return mw_is(r, DXGI_FORMAT_NV12); }
static inline D3D10DDI_HRESOURCE mw_uv(D3D10DDI_HRESOURCE r) { D3D10DDI_HRESOURCE h; h.pDrvPrivate = &mw_nv_of(r)->uv; return h; }

static void
mw_nv12_create(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATERESOURCE *a, D3D10DDI_HRESOURCE h, D3D10DDI_HRTRESOURCE rt)
{
   struct mw_nv *n = mw_nv_of(h);
   memset(h.pDrvPrivate, 0, MW_NV_AT + sizeof(*n));
   if ((a->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) || a->MipLevels != 1) {
      mw_log("NV12 texture %ux%u with flags %x refused", a->pMipInfoList[0].TexelWidth, a->pMipInfoList[0].TexelHeight, a->MiscFlags);
      SetError(d, E_OUTOFMEMORY);
      return;
   }
   D3D11DDIARG_CREATERESOURCE b = *a;
   D3D10DDI_MIPINFO m = a->pMipInfoList[0];
   D3D10_DDIARG_SUBRESOURCE_UP *up = NULL;
   n->w = m.TexelWidth;
   n->h = m.TexelHeight;
   n->pitch = (n->w + 63) & ~63u;
   n->size = n->pitch * (n->h + (n->h + 1) / 2);
   b.BindFlags &= 0x28;
   if (a->Usage != D3D10_DDI_USAGE_STAGING)
      b.BindFlags |= 8;
   b.DecoderBufferType = D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN;
   b.Format = DXGI_FORMAT_R8_UNORM;
   mw_t10.pfnCreateResource(d, (const D3D10DDIARG_CREATERESOURCE *)&b, h, rt);
   m.TexelWidth = m.PhysicalWidth = (n->w + 1) / 2;
   m.TexelHeight = m.PhysicalHeight = (n->h + 1) / 2;
   b.pMipInfoList = &m;
   b.Format = DXGI_FORMAT_R8G8_UNORM;
   if (a->pInitialDataUP) {
      up = (D3D10_DDIARG_SUBRESOURCE_UP *)malloc(a->ArraySize * sizeof(*up));
      for (UINT i = 0; up && i < a->ArraySize; i++) {
         up[i] = a->pInitialDataUP[i];
         up[i].pSysMem = (char *)up[i].pSysMem + (size_t)up[i].SysMemPitch * n->h;
      }
      b.pInitialDataUP = up;
   }
   mw_t10.pfnCreateResource(d, (const D3D10DDIARG_CREATERESOURCE *)&b, mw_uv(h), rt);
   free(up);
   CastResource(h)->Format = DXGI_FORMAT_NV12;
}

static void
mw_nv12_put(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE h, UINT sub, const D3D10_DDI_BOX *box, const void *p, UINT row)
{
   const UINT rows = box ? box->bottom - box->top : mw_nv_of(h)->h;
   D3D10_DDI_BOX c;
   mw_t10.pfnResourceUpdateSubresourceUP(d, h, sub, box, p, row, 0);
   if (box) {
      c = *box;
      c.left /= 2; c.top /= 2; c.right = (c.right + 1) / 2; c.bottom = (c.bottom + 1) / 2;
   }
   mw_t10.pfnResourceUpdateSubresourceUP(d, mw_uv(h), sub, box ? &c : NULL, (const char *)p + (size_t)row * rows, row, 0);
}

static void
mw_nv12_copy(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, UINT dsub, UINT x, UINT y, D3D10DDI_HRESOURCE src, UINT ssub,
             const D3D10_DDI_BOX *box)
{
   D3D10_DDI_BOX c;
   mw_t10.pfnResourceCopyRegion(d, dst, dsub, x, y, 0, src, ssub, box);
   if (box) {
      c = *box;
      c.left /= 2; c.top /= 2; c.right = (c.right + 1) / 2; c.bottom = (c.bottom + 1) / 2;
   }
   mw_t10.pfnResourceCopyRegion(d, mw_uv(dst), dsub, x / 2, y / 2, 0, mw_uv(src), ssub, box ? &c : NULL);
}

static void
mw_nv12_map(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE h, UINT sub, D3D10_DDI_MAP map, UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *o)
{
   struct mw_nv *n = mw_nv_of(h);
   o->pData = NULL;
   o->RowPitch = n->pitch;
   o->DepthPitch = n->size;
   if (!n->mem && !(n->mem = (uint8_t *)calloc(1, n->size))) {
      SetError(d, E_OUTOFMEMORY);
      return;
   }
   n->write = map != D3D10_DDI_MAP_READ;
   n->sub = sub;
   if (map == D3D10_DDI_MAP_READ || map == D3D10_DDI_MAP_READWRITE || map == D3D10_DDI_MAP_WRITE) {
      for (unsigned p = 0; p < 2; p++) {
         D3D10DDI_MAPPED_SUBRESOURCE m = { 0 };
         D3D10DDI_HRESOURCE r = p ? mw_uv(h) : h;
         mw_t10.pfnStagingResourceMap(d, r, sub, D3D10_DDI_MAP_READ, p ? 0 : flags, &m);
         if (!m.pData)
            return;
         const unsigned rows = p ? (n->h + 1) / 2 : n->h, bytes = p ? (n->w + 1) & ~1u : n->w;
         uint8_t *to = n->mem + (p ? (size_t)n->pitch * n->h : 0);
         for (unsigned y = 0; y < rows; y++)
            memcpy(to + (size_t)y * n->pitch, (const char *)m.pData + (size_t)y * m.RowPitch, bytes);
         mw_t10.pfnStagingResourceUnmap(d, r, sub);
      }
   }
   o->pData = n->mem;
}

#define MW11_MAP(name, f10) \
static void APIENTRY name(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE h, UINT sub, D3D10_DDI_MAP map, UINT flags, \
                          D3D10DDI_MAPPED_SUBRESOURCE *o) \
{ \
   if (mw_is_nv12(h)) mw_nv12_map(d, h, sub, map, flags, o); \
   else if (mw_is(h, MW_DECODER_BUFFER)) { o->pData = mw_nv_of(h)->mem; o->RowPitch = o->DepthPitch = mw_nv_of(h)->size; } \
   else mw_t10.f10(d, h, sub, map, flags, o); \
}
#define MW11_UNMAP(name, f10) \
static void APIENTRY name(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE h, UINT sub) \
{ \
   if (mw_is_nv12(h)) { struct mw_nv *n = mw_nv_of(h); if (n->write && n->mem) mw_nv12_put(d, h, sub, NULL, n->mem, n->pitch); } \
   else if (!mw_is(h, MW_DECODER_BUFFER)) mw_t10.f10(d, h, sub); \
}
MW11_MAP(mw11_map, pfnResourceMap)
MW11_MAP(mw11_map_dyn, pfnDynamicResourceMapDiscard)
MW11_MAP(mw11_map_st, pfnStagingResourceMap)
MW11_MAP(mw11_map_ia, pfnDynamicIABufferMapDiscard)
MW11_MAP(mw11_map_iano, pfnDynamicIABufferMapNoOverwrite)
MW11_UNMAP(mw11_unmap, pfnResourceUnmap)
MW11_UNMAP(mw11_unmap_dyn, pfnDynamicResourceUnmap)
MW11_UNMAP(mw11_unmap_st, pfnStagingResourceUnmap)
MW11_UNMAP(mw11_unmap_ia, pfnDynamicIABufferUnmap)

static void APIENTRY
mw11_destroy(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE h)
{
   if (mw_is(h, MW_DECODER_BUFFER)) {
      free(mw_nv_of(h)->mem);
      return;
   }
   if (mw_is_nv12(h)) {
      free(mw_nv_of(h)->mem);
      mw_t10.pfnDestroyResource(d, mw_uv(h));
   }
   mw_t10.pfnDestroyResource(d, h);
}

static void APIENTRY
mw11_copy(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, D3D10DDI_HRESOURCE src)
{
   if (mw_is_nv12(dst) && mw_is_nv12(src))
      mw_t10.pfnResourceCopy(d, mw_uv(dst), mw_uv(src));
   mw_t10.pfnResourceCopy(d, dst, src);
}

static void APIENTRY
mw11_rtv(D3D10DDI_HDEVICE d, const D3D10DDIARG_CREATERENDERTARGETVIEW *a, D3D10DDI_HRENDERTARGETVIEW h,
         D3D10DDI_HRTRENDERTARGETVIEW rt)
{
   D3D10DDIARG_CREATERENDERTARGETVIEW b = *a;
   if (mw_is_nv12(a->hDrvResource) && a->Format == DXGI_FORMAT_R8G8_UNORM)
      b.hDrvResource = mw_uv(a->hDrvResource);
   mw_t10.pfnCreateRenderTargetView(d, &b, h, rt);
}

static void APIENTRY
mw11_format(D3D10DDI_HDEVICE d, DXGI_FORMAT f, UINT *caps)
{
   if (f == DXGI_FORMAT_NV12)
      *caps = 0x1 | 0x2 | 0x20;
   else
      mw_t10.pfnCheckFormatSupport(d, f, caps);
}

struct mwv_esc {
   unsigned int Magic, Op;
   int Status;
   unsigned int Reserved, Cmd, Session, Width, Height;
   unsigned long long BitsVa, OutVa, OutSize;
   unsigned int BitsSize, HeaderSize, Pitch, Error, DecodeUs, CopyUs;
};

static int
mwv_call(struct mwv_esc *e, unsigned cmd)
{
   typedef LONG (APIENTRY *enum_fn)(D3DKMT_ENUMADAPTERS2 *);
   typedef LONG (APIENTRY *esc_fn)(const D3DKMT_ESCAPE *);
   static D3DKMT_HANDLE ad;
   HMODULE g = GetModuleHandleA("gdi32.dll");
   if (!g) g = LoadLibraryA("gdi32.dll");
   if (!g) return -1;
   esc_fn esc = (esc_fn)GetProcAddress(g, "D3DKMTEscape");
   enum_fn all = (enum_fn)GetProcAddress(g, "D3DKMTEnumAdapters2");
   D3DKMT_ADAPTERINFO ai[16];
   D3DKMT_ENUMADAPTERS2 ea;
   memset(&ea, 0, sizeof ea);
   ea.NumAdapters = ad ? 0 : 16;
   ea.pAdapters = ai;
   if (!esc || !all || (!ad && all(&ea) < 0)) return -1;
   int s = -1;
   for (UINT i = 0; i < (ad ? 1 : ea.NumAdapters); i++) {
      D3DKMT_ESCAPE x;
      memset(&x, 0, sizeof x);
      e->Magic = 0x6365776Du; e->Op = 15; e->Status = -1; e->Cmd = cmd;
      x.hAdapter = ad ? ad : ai[i].hAdapter;
      x.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
      x.pPrivateDriverData = e;
      x.PrivateDriverDataSize = sizeof(*e);
      const LONG r = esc(&x);
      s = r < 0 ? r : e->Status;
      if (r >= 0 && !s) { ad = x.hAdapter; break; }
   }
   return s;
}

struct mwv_bits { uint8_t b[1024]; unsigned n; };
static void
mwv_u(struct mwv_bits *o, unsigned n, unsigned v)
{
   while (n--) {
      if (o->n < sizeof(o->b) * 8 && (v >> n & 1))
         o->b[o->n >> 3] |= 0x80 >> (o->n & 7);
      o->n++;
   }
}
static void
mwv_ue(struct mwv_bits *o, unsigned v)
{
   unsigned l = 0;
   while ((v + 1) >> (l + 1)) l++;
   mwv_u(o, l, 0);
   mwv_u(o, l + 1, v + 1);
}
static void mwv_se(struct mwv_bits *o, int v) { mwv_ue(o, v > 0 ? 2 * v - 1 : -2 * v); }

static unsigned
mwv_nal(uint8_t *to, unsigned header, struct mwv_bits *o)
{
   unsigned k = 0, zeros = 0;
   mwv_u(o, 1, 1);
   to[k++] = 0; to[k++] = 0; to[k++] = 0; to[k++] = 1; to[k++] = header;
   for (unsigned i = 0; i < (o->n + 7) / 8; i++) {
      if (zeros >= 2 && o->b[i] <= 3) { to[k++] = 3; zeros = 0; }
      to[k++] = o->b[i];
      zeros = o->b[i] ? 0 : zeros + 1;
   }
   return k;
}

static unsigned
mwv_read_ue(const uint8_t *p, unsigned *at)
{
   unsigned z = 0, v = 0;
   while (z < 24 && !(p[*at >> 3] >> (7 - (*at & 7)) & 1)) { z++; (*at)++; }
   for (unsigned i = 0; i <= z; i++, (*at)++)
      v = v << 1 | (p[*at >> 3] >> (7 - (*at & 7)) & 1);
   return v - 1;
}

#pragma pack(push, 1)
struct mwv_pic {
   USHORT w1, h1;
   UCHAR curr, refs;
   USHORT bits;
   UCHAR luma8, chroma8;
   USHORT r16;
   UINT status;
   UCHAR list[16];
   INT poc[2], pocs[16][2];
   CHAR qs, cqp, cqp2;
   UCHAR more;
   CHAR qp;
   UCHAR l0, l1, r8a;
   USHORT frame_nums[16];
   UINT used;
   USHORT missing, frame_num;
   UCHAR log2_frame, poc_type, log2_poc, delta_zero, direct8, cabac, poc_present, groups1;
   UCHAR group_type, deblock, redundant, r8b;
   USHORT group_rate;
};
struct mwv_qm { UCHAR q4[6][16], q8[2][64]; };
struct mwv_slice { UINT at, bytes; USHORT chop; };
#pragma pack(pop)
static_assert(sizeof(struct mwv_slice) == 10, "DXVA_Slice_H264_Short");

static unsigned
mwv_sps(uint8_t *to, const struct mwv_pic *p)
{
   static const struct { unsigned level, mbs; } lv[] = { { 30, 8100 }, { 31, 18000 }, { 32, 20480 }, { 40, 32768 }, { 50, 110400 }, { 51, 184320 } };
   const unsigned mbs = (p->w1 + 1) * (p->h1 + 1), one = p->bits >> 12 & 1, refs = MAX2(p->refs, 1);
   struct mwv_bits o;
   unsigned l = 0;
   memset(&o, 0, sizeof o);
   while (l < ARRAY_SIZE(lv) - 1 && lv[l].mbs < mbs * refs) l++;
   mwv_u(&o, 8, 100); mwv_u(&o, 8, 0); mwv_u(&o, 8, lv[l].level);
   mwv_ue(&o, 0);
   mwv_ue(&o, 1); mwv_ue(&o, 0); mwv_ue(&o, 0); mwv_u(&o, 1, 0); mwv_u(&o, 1, 0);
   mwv_ue(&o, p->log2_frame);
   mwv_ue(&o, p->poc_type);
   if (p->poc_type == 0) mwv_ue(&o, p->log2_poc);
   else if (p->poc_type == 1) { mwv_u(&o, 1, p->delta_zero); mwv_se(&o, 0); mwv_se(&o, 0); mwv_ue(&o, 0); }
   mwv_ue(&o, p->refs);
   mwv_u(&o, 1, 0);
   mwv_ue(&o, p->w1);
   mwv_ue(&o, one ? p->h1 : (p->h1 + 1u) / 2 - 1);
   mwv_u(&o, 1, one);
   if (!one) mwv_u(&o, 1, p->bits >> 1 & 1);
   mwv_u(&o, 1, p->direct8);
   mwv_u(&o, 1, 0);
   mwv_u(&o, 1, 1);
   mwv_u(&o, 8, 0);
   mwv_u(&o, 1, 1);
   mwv_u(&o, 1, 1); mwv_ue(&o, 0); mwv_ue(&o, 0); mwv_ue(&o, 16); mwv_ue(&o, 16); mwv_ue(&o, refs); mwv_ue(&o, refs);
   return mwv_nal(to, 0x67, &o);
}

static unsigned
mwv_pps(uint8_t *to, unsigned id, const struct mwv_pic *p, const struct mwv_qm *q)
{
   const unsigned t8 = p->bits >> 13 & 1;
   struct mwv_bits o;
   bool flat = true;
   memset(&o, 0, sizeof o);
   mwv_ue(&o, id); mwv_ue(&o, 0);
   mwv_u(&o, 1, p->cabac); mwv_u(&o, 1, p->poc_present);
   mwv_ue(&o, 0);
   mwv_ue(&o, p->l0); mwv_ue(&o, p->l1);
   mwv_u(&o, 1, p->bits >> 8 & 1); mwv_u(&o, 2, p->bits >> 9 & 3);
   mwv_se(&o, p->qp); mwv_se(&o, p->qs); mwv_se(&o, p->cqp);
   mwv_u(&o, 1, p->deblock); mwv_u(&o, 1, p->bits >> 7 & 1); mwv_u(&o, 1, p->redundant);
   mwv_u(&o, 1, t8);
   for (unsigned i = 0; q && i < sizeof(*q); i++)
      if (((const UCHAR *)q)[i] != 16) flat = false;
   if (!q || !q->q4[0][0]) flat = true;
   mwv_u(&o, 1, !flat);
   for (unsigned i = 0; !flat && i < 6 + 2 * t8; i++) {
      const UCHAR *l = i < 6 ? q->q4[i] : q->q8[i - 6];
      int last = 8;
      mwv_u(&o, 1, 1);
      for (unsigned k = 0; k < (i < 6 ? 16u : 64u); k++) { mwv_se(&o, (int8_t)(l[k] - last)); last = l[k]; }
   }
   mwv_se(&o, p->cqp2);
   return mwv_nal(to, 0x68, &o);
}

#define MWV_BITS 0x1f0000u
#define MWV_HEAD 0x2000u
struct mwv_dec {
   unsigned w, h, session, n, pictures, bad, us, copy_us;
   bool vp9, fresh;
   struct { UCHAR curr, profile; USHORT bits; UINT w, h; UCHAR luma8, chroma8; } v9;
   uint8_t *bits;
   uint8_t *out;
   Resource *target;
   D3D10DDI_HRESOURCE htarget;
   unsigned slice;
   bool has_pic, has_qm, idr;
   struct mwv_pic pic;
   struct mwv_qm qm;
   uint32_t ids;
   uint8_t sps[128], pps[1024];
   unsigned nsps, npps;
};
struct mwv_view { D3D10DDI_HRESOURCE res; unsigned slice; };

static SIZE_T APIENTRY mwv_dec_size(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEODECODER *a) { return sizeof(struct mwv_dec); }

static int
mwv_open(struct mwv_dec *v)
{
   struct mwv_esc e;
   memset(&e, 0, sizeof e);
   e.Width = v->w;
   e.Height = v->h;
   e.HeaderSize = v->vp9 ? 5 : 0;
   int s = mwv_call(&e, 1);
   v->session = s ? 0 : e.Session;
   v->nsps = v->npps = 0;
   v->fresh = true;
   if (!s && e.Error != e.HeaderSize) {
      e.Session = v->session;
      mwv_call(&e, 3);
      v->session = 0;
      s = -1;
   }
   mw_log("video: %s decoder %ux%u: session %u, %x", v->vp9 ? "VP9" : "H.264", v->w, v->h, v->session, s);
   return s;
}

static void
mwv_close(struct mwv_dec *v)
{
   struct mwv_esc e;
   memset(&e, 0, sizeof e);
   e.Session = v->session;
   if (v->session)
      mwv_call(&e, 3);
   v->session = 0;
}

static HRESULT APIENTRY
mwv_create(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEODECODER *a, D3D11_1DDI_HDECODE h, D3D11_1DDI_HRTDECODE rt)
{
   struct mwv_dec *v = (struct mwv_dec *)h.pDrvPrivate;
   memset(v, 0, sizeof *v);
   if (!mwv_known(&a->Desc.Guid) || a->Desc.OutputFormat != DXGI_FORMAT_NV12)
      return E_INVALIDARG;
   v->vp9 = IsEqualGUID(a->Desc.Guid, mw_vp9_vld);
   v->w = (a->Desc.SampleWidth + 1) & ~1u;
   v->h = (a->Desc.SampleHeight + 1) & ~1u;
   v->bits = (uint8_t *)malloc(MWV_HEAD + MWV_BITS);
   v->out = (uint8_t *)malloc((size_t)v->w * v->h * 3 / 2);
   if (!v->bits || !v->out || mwv_open(v)) {
      const bool mem = v->bits && v->out;
      free(v->bits);
      free(v->out);
      v->bits = v->out = NULL;
      return mem ? E_FAIL : E_OUTOFMEMORY;
   }
   return S_OK;
}

static void APIENTRY
mwv_destroy(D3D10DDI_HDEVICE d, D3D11_1DDI_HDECODE h)
{
   struct mwv_dec *v = (struct mwv_dec *)h.pDrvPrivate;
   mwv_close(v);
   if (v->pictures)
      mw_log("video: %u pictures, %u bad, decoding %u us, copying %u us each", v->pictures, v->bad, v->us / v->pictures,
             v->copy_us / v->pictures);
   free(v->bits);
   free(v->out);
   v->bits = v->out = NULL;
}

static HRESULT APIENTRY
mwv_view_create(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *a, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW h,
                D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW rt)
{
   struct mwv_view *w = (struct mwv_view *)h.pDrvPrivate;
   w->res = a->hDrvResource;
   w->slice = a->FirstArraySlice;
   return mw_is_nv12(w->res) ? S_OK : E_INVALIDARG;
}

static HRESULT APIENTRY
mwv_begin(D3D10DDI_HDEVICE d, D3D11_1DDI_HDECODE h, const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *a)
{
   struct mwv_dec *v = (struct mwv_dec *)h.pDrvPrivate;
   const struct mwv_view *w = (const struct mwv_view *)a->hOutputView.pDrvPrivate;
   v->n = 0;
   v->ids = 0;
   v->has_pic = v->has_qm = v->idr = false;
   v->target = w ? CastResource(w->res) : NULL;
   v->htarget = w ? w->res : v->htarget;
   v->slice = w ? w->slice : 0;
   return w ? S_OK : E_INVALIDARG;
}

static void
mwv_add(struct mwv_dec *v, const uint8_t *p, unsigned n)
{
   uint8_t *to = v->bits + MWV_HEAD + v->n;
   if (n < 8 || v->n + n + 4 > MWV_BITS) return;
   if (v->vp9) {
      while (n > 8 && p[0] <= 1) { p++; n--; }
      memcpy(to, p, n);
      v->n += n;
      return;
   }
   const unsigned sc = !p[0] && !p[1] ? (p[2] == 1 ? 3 : !p[2] && p[3] == 1 ? 4 : 0) : 0;
   if (!sc) { to[0] = to[1] = 0; to[2] = 1; to += 3; v->n += 3; }
   memcpy(to, p, n);
   v->n += n;
   const uint8_t *nal = p + sc;
   if ((nal[0] & 31) == 5) v->idr = true;
   if ((nal[0] & 31) == 5 || (nal[0] & 31) == 1) {
      uint8_t s[24] = { 0 };
      unsigned at = 0, k = 0, z = 0;
      for (unsigned i = sc + 1; i < n && k < 16; i++) {
         if (z >= 2 && p[i] == 3) { z = 0; continue; }
         z = p[i] ? 0 : z + 1;
         s[k++] = p[i];
      }
      mwv_read_ue(s, &at);
      mwv_read_ue(s, &at);
      const unsigned id = mwv_read_ue(s, &at);
      if (id < 32) v->ids |= 1u << id;
   }
}

static HRESULT APIENTRY
mwv_submit(D3D10DDI_HDEVICE d, D3D11_1DDI_HDECODE h, UINT n, const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *b)
{
   struct mwv_dec *v = (struct mwv_dec *)h.pDrvPrivate;
   const uint8_t *bits = NULL, *ctl = NULL;
   unsigned nbits = 0, nctl = 0;
   for (UINT i = 0; i < n; i++) {
      if (!mw_is(b[i].hResource, MW_DECODER_BUFFER)) return E_INVALIDARG;
      const struct mw_nv *m = mw_nv_of(b[i].hResource);
      if (b[i].DataOffset > m->size || b[i].DataSize > m->size - b[i].DataOffset) return E_INVALIDARG;
      const uint8_t *p = m->mem + b[i].DataOffset;
      const unsigned size = b[i].DataSize;
      switch (b[i].BufferType) {
      case D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS:
         if (size < (v->vp9 ? sizeof(v->v9) : sizeof(v->pic))) return E_INVALIDARG;
         if (v->vp9) memcpy(&v->v9, p, sizeof(v->v9));
         else memcpy(&v->pic, p, sizeof(v->pic));
         v->has_pic = true;
         break;
      case D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX:
         if (v->vp9) break;
         if (size < sizeof(v->qm)) return E_INVALIDARG;
         memcpy(&v->qm, p, sizeof(v->qm));
         v->has_qm = true;
         break;
      case D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL: ctl = p; nctl = size / sizeof(struct mwv_slice); break;
      case D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM: bits = p; nbits = size; break;
      default: break;
      }
   }
   for (unsigned i = 0; bits && i < nctl; i++) {
      struct mwv_slice s;
      memcpy(&s, ctl + i * sizeof(s), sizeof(s));
      if (s.at < nbits)
         mwv_add(v, bits + s.at, MIN2(s.bytes, nbits - s.at));
   }
   return S_OK;
}

static void
mwv_store(D3D10DDI_HDEVICE d, struct mwv_dec *v)
{
   const struct mw_nv *t = mw_nv_of(v->htarget);
   D3D10_DDI_BOX box = { 0, 0, 0, (LONG)MIN2(v->w, t->w), (LONG)MIN2(v->h, t->h), 1 };
   D3D10_DDI_BOX half = { 0, 0, 0, box.right / 2, box.bottom / 2, 1 };
   mw_t10.pfnResourceUpdateSubresourceUP(d, v->htarget, v->slice, &box, v->out, v->w, 0);
   mw_t10.pfnResourceUpdateSubresourceUP(d, mw_uv(v->htarget), v->slice, &half, v->out + (size_t)v->w * v->h, v->w, 0);
}

static void
mwv_end_vp9(D3D10DDI_HDEVICE d, struct mwv_dec *v)
{
   const unsigned w = (v->v9.w + 1) & ~1u, h = (v->v9.h + 1) & ~1u;
   const bool key = !(v->v9.bits & 1);
   int s = 0;
   v->pictures++;
   if (!v->has_pic || !v->n || !v->target || v->v9.profile || v->v9.luma8 || v->v9.chroma8 || (!key && (w != v->w || h != v->h))) {
      if (v->bad++ < 5)
         mw_log("video: a VP9 frame of a kind that isn't decoded (%ux%u, profile %u, flags %x)", v->v9.w, v->v9.h, v->v9.profile, v->v9.bits);
      return;
   }
   if (w != v->w || h != v->h) {
      uint8_t *out = (uint8_t *)malloc((size_t)w * h * 3 / 2);
      if (!out)
         return;
      free(v->out);
      v->out = out;
      mwv_close(v);
      v->w = w;
      v->h = h;
      s = mwv_open(v);
   }
   struct mwv_esc e;
   memset(&e, 0, sizeof e);
   e.Session = v->session;
   e.BitsVa = (ULONG_PTR)(v->bits + MWV_HEAD);
   e.BitsSize = v->n;
   e.HeaderSize = v->fresh ? v->n : 0;
   e.OutVa = (ULONG_PTR)v->out;
   e.Pitch = v->w;
   e.OutSize = (size_t)v->w * v->h * 3 / 2;
   if (!s)
      s = v->session ? mwv_call(&e, 2) : -1;
   if ((s || e.Error) && v->bad++ < 20)
      mw_log("video: VP9 frame %u: %x, error %x", v->pictures, s, e.Error);
   if (s)
      return;
   v->fresh = false;
   v->us += e.DecodeUs;
   v->copy_us += e.CopyUs;
   mwv_store(d, v);
}

static void APIENTRY
mwv_end(D3D10DDI_HDEVICE d, D3D11_1DDI_HDECODE h)
{
   struct mwv_dec *v = (struct mwv_dec *)h.pDrvPrivate;
   if (v->vp9) {
      mwv_end_vp9(d, v);
      return;
   }
   uint8_t sps[sizeof(v->sps) * 2], pps[MWV_HEAD - 256];
   const struct mwv_pic *p = &v->pic;
   v->pictures++;
   if (!v->has_pic || !v->n || !v->ids || !v->target || (p->bits & 1) || p->groups1 || (p->bits >> 4 & 3) != 1 || p->luma8 || p->chroma8) {
      if (v->bad++ < 5)
         mw_log("video: a picture of a kind that isn't decoded (params %d, %u bytes, flags %x)", v->has_pic, v->n, p->bits);
      return;
   }
   const unsigned nsps = mwv_sps(sps, p);
   unsigned npps = 0, one = 0;
   for (unsigned id = 0; id < 32; id++)
      if (v->ids >> id & 1 && npps + 1024 < sizeof(pps)) {
         npps += mwv_pps(pps + npps, id, p, v->has_qm ? &v->qm : NULL);
         one = npps;
      }
   if (v->nsps && (nsps != v->nsps || memcmp(sps, v->sps, nsps))) {
      mwv_close(v);
      mwv_open(v);
   }
   unsigned head = 0;
   const bool first = !v->nsps;
   if (first || v->idr) head += nsps;
   if (head || npps != v->npps || memcmp(pps, v->pps, MIN2(npps, sizeof(v->pps)))) head += npps;
   uint8_t *start = v->bits + MWV_HEAD - head, *at = start;
   if (head > npps || (head && head != npps)) { memcpy(at, sps, nsps); at += nsps; }
   if (head) memcpy(at, pps, npps);
   struct mwv_esc e;
   memset(&e, 0, sizeof e);
   e.Session = v->session;
   e.BitsVa = (ULONG_PTR)start;
   e.BitsSize = head + v->n;
   e.HeaderSize = first ? head : 0;
   e.OutVa = (ULONG_PTR)v->out;
   e.Pitch = v->w;
   e.OutSize = (size_t)v->w * v->h * 3 / 2;
   const int s = v->session ? mwv_call(&e, 2) : -1;
   if (s || e.Error)
      if (v->bad++ < 20)
         mw_log("video: picture %u: %x, error %x", v->pictures, s, e.Error);
   if (s)
      return;
   v->us += e.DecodeUs;
   v->copy_us += e.CopyUs;
   memcpy(v->sps, sps, MIN2(nsps, sizeof(v->sps)));
   v->nsps = nsps;
   memcpy(v->pps, pps, MIN2(npps, sizeof(v->pps)));
   v->npps = one <= sizeof(v->pps) ? npps : 0;
   mwv_store(d, v);
}
