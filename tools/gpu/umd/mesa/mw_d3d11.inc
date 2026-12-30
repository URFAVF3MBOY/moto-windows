/* SPDX-License-Identifier: MIT */
#include "mw_sm5.h"
#include "util/u_draw.h"
#include "util/u_inlines.h"

#ifndef MW_LOG_FIRST
#define MW_LOG_FIRST(n, ...) do { static LONG c; if (InterlockedIncrement(&c) <= (n)) mw_log(__VA_ARGS__); } while (0)
#endif

enum { L5_VIEWS = 128, L5_UAVS = 64, L5_CBS = 14, L5_AT = 256 };

struct l5_variant { uint8_t cp, spacing, prim, patch; void *cso; };

struct l5_shader {
   Shader base;
   struct mw_sm5_map map;
   unsigned stage, ncode, nin, nout, npatch, nvar;
   uint32_t *code;
   struct mw_sig in[32], out[32], patch[32];
   struct l5_variant var[8];
   bool tgsi;
};

struct l5_buf { Resource *r; unsigned off, size; };

struct l5_uav {
   Resource *r;
   bool typed;
   unsigned off, size;
   struct pipe_image_view v;
   struct pipe_resource *counter;
};

struct l5_stage {
   ShaderResourceView *srv[L5_VIEWS];
   void *samp[16];
   struct { struct pipe_resource *r; unsigned off, size; } cb[L5_CBS];
   struct l5_shader *sh;
   unsigned ntex, nbuf, nimg, dirty;
};
enum { DIRTY_TEX = 1, DIRTY_CB = 2, DIRTY_BUF = 4, DIRTY_ALL = 7 };

struct l5 {
   struct l5_stage s[PIPE_SHADER_COMPUTE + 1];
   struct l5_uav *gfx[L5_UAVS], *cs[L5_UAVS];
   void *no_sampler, *ds;
   unsigned patch;
   bool tess;
};

static struct l5 *
l5_of(Device *dev)
{
   if (!dev->l5) {
      struct l5 *l = (struct l5 *)calloc(1, sizeof *l);
      struct pipe_sampler_state s;
      memset(&s, 0, sizeof s);
      s.max_lod = 1000;
      s.seamless_cube_map = 1;
      l->no_sampler = dev->pipe->create_sampler_state(dev->pipe, &s);
      dev->l5 = l;
   }
   return dev->l5;
}

static void l5_log(const char *s) { MW_LOG_FIRST(200, "%s", s); }

template <class E> static unsigned
l5_sig(struct mw_sig *to, const E *from, UINT n)
{
   n = from ? MIN2(n, 32u) : 0;
   for (UINT i = 0; i < n; i++) {
      to[i].sv = (uint8_t)from[i].SystemValue;
      to[i].reg = (uint8_t)from[i].Register;
      to[i].mask = (uint8_t)from[i].Mask;
      to[i].type = (uint8_t)from[i].RegisterComponentType;
   }
   return n;
}

static void *
l5_compile(Device *dev, struct l5_shader *sh, const struct mw_sm5_map *hs)
{
   struct pipe_context *pipe = dev->pipe;
   struct mw_sm5_in in;
   memset(&in, 0, sizeof in);
   in.code = sh->code;
   in.in = sh->in;
   in.out = sh->out;
   in.patch = sh->patch;
   in.nin = sh->nin;
   in.nout = sh->nout;
   in.npatch = sh->npatch;
   if (hs) {
      in.hs_cp = hs->hs_cp;
      in.hs_spacing = hs->hs_spacing;
      in.hs_prim = hs->hs_prim;
      in.hs_patch = hs->hs_patch;
   }
   in.log = l5_log;
   in.dump = getenv("MW_SM5DUMP") != NULL;
   struct nir_shader *nir = mw_sm5_to_nir(pipe->screen, &in, &sh->map);
   if (!nir)
      return NULL;
   if (sh->stage == PIPE_SHADER_COMPUTE) {
      struct pipe_compute_state c;
      memset(&c, 0, sizeof c);
      c.ir_type = PIPE_SHADER_IR_NIR;
      c.prog = nir;
      c.static_shared_mem = sh->map.shared_size;
      return pipe->create_compute_state(pipe, &c);
   }
   struct pipe_shader_state s;
   memset(&s, 0, sizeof s);
   s.type = PIPE_SHADER_IR_NIR;
   s.ir.nir = nir;
   switch (sh->stage) {
   case PIPE_SHADER_VERTEX: return pipe->create_vs_state(pipe, &s);
   case PIPE_SHADER_FRAGMENT: return pipe->create_fs_state(pipe, &s);
   case PIPE_SHADER_GEOMETRY: return pipe->create_gs_state(pipe, &s);
   case PIPE_SHADER_TESS_CTRL: return pipe->create_tcs_state(pipe, &s);
   default: return pipe->create_tes_state(pipe, &s);
   }
}

static struct l5_shader *
l5_make(D3D10DDI_HDEVICE d, D3D10DDI_HSHADER h, const UINT *code, unsigned stage)
{
   struct l5_shader *sh = (struct l5_shader *)h.pDrvPrivate;
   memset(sh, 0, sizeof *sh);
   sh->stage = sh->base.type = stage;
   sh->base.output_resolved = true;
   sh->ncode = code[1];
   sh->code = (uint32_t *)malloc(sh->ncode * 4);
   if (sh->code)
      memcpy(sh->code, code, sh->ncode * 4);
   else
      SetError(d, E_OUTOFMEMORY);
   return sh;
}

static void
l5_built(D3D10DDI_HDEVICE d, struct l5_shader *sh)
{
   if (!sh->code)
      return;
   sh->base.handle = l5_compile(CastDevice(d), sh, NULL);
   if (!sh->base.handle)
      mw_log("level 11: shader of stage %u not made", sh->stage);
}

static SIZE_T APIENTRY l5_shader_size(void) { return sizeof(struct l5_shader); }

#define L5_CREATE(name, st) \
static void APIENTRY name(D3D10DDI_HDEVICE d, const UINT *code, D3D10DDI_HSHADER h, D3D10DDI_HRTSHADER rt, \
                          const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) \
{ \
   struct l5_shader *sh = l5_make(d, h, code, st); \
   if (s) { \
      sh->nin = l5_sig(sh->in, s->pInputSignature, s->NumInputSignatureEntries); \
      sh->nout = l5_sig(sh->out, s->pOutputSignature, s->NumOutputSignatureEntries); \
   } \
   l5_built(d, sh); \
}
L5_CREATE(l5_create_vs, PIPE_SHADER_VERTEX)
L5_CREATE(l5_create_ps, PIPE_SHADER_FRAGMENT)
L5_CREATE(l5_create_gs, PIPE_SHADER_GEOMETRY)

static void
l5_create_tess(D3D10DDI_HDEVICE d, const UINT *code, D3D10DDI_HSHADER h, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *s,
               unsigned stage)
{
   struct l5_shader *sh = l5_make(d, h, code, stage);
   if (s) {
      sh->nin = l5_sig(sh->in, s->pInputSignature, s->NumInputSignatureEntries);
      sh->nout = l5_sig(sh->out, s->pOutputSignature, s->NumOutputSignatureEntries);
      sh->npatch = l5_sig(sh->patch, s->pPatchConstantSignature, s->NumPatchConstantSignatureEntries);
   }
   if (stage == PIPE_SHADER_TESS_CTRL)
      l5_built(d, sh);
}

static void APIENTRY
l5_create_hs(D3D10DDI_HDEVICE d, const UINT *code, D3D10DDI_HSHADER h, D3D10DDI_HRTSHADER rt,
             const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *s)
{
   l5_create_tess(d, code, h, s, PIPE_SHADER_TESS_CTRL);
}

static void APIENTRY
l5_create_ds(D3D10DDI_HDEVICE d, const UINT *code, D3D10DDI_HSHADER h, D3D10DDI_HRTSHADER rt,
             const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *s)
{
   l5_create_tess(d, code, h, s, PIPE_SHADER_TESS_EVAL);
}

static void APIENTRY
l5_create_cs(D3D10DDI_HDEVICE d, const UINT *code, D3D10DDI_HSHADER h, D3D10DDI_HRTSHADER rt)
{
   l5_built(d, l5_make(d, h, code, PIPE_SHADER_COMPUTE));
}

static void APIENTRY
l5_create_so(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *a, D3D10DDI_HSHADER h,
             D3D10DDI_HRTSHADER rt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s)
{
   struct l5_shader *sh = (struct l5_shader *)h.pDrvPrivate;
   memset(sh, 0, sizeof *sh);
   mw11_so(d, a, h, rt, s);
   sh->tgsi = true;
   sh->stage = PIPE_SHADER_GEOMETRY;
}

static void
l5_delete(struct pipe_context *pipe, unsigned stage, void *cso)
{
   if (!cso)
      return;
   switch (stage) {
   case PIPE_SHADER_VERTEX: pipe->delete_vs_state(pipe, cso); break;
   case PIPE_SHADER_FRAGMENT: pipe->delete_fs_state(pipe, cso); break;
   case PIPE_SHADER_GEOMETRY: pipe->delete_gs_state(pipe, cso); break;
   case PIPE_SHADER_TESS_CTRL: pipe->delete_tcs_state(pipe, cso); break;
   case PIPE_SHADER_TESS_EVAL: pipe->delete_tes_state(pipe, cso); break;
   default: pipe->delete_compute_state(pipe, cso);
   }
}

static void APIENTRY
l5_destroy_shader(D3D10DDI_HDEVICE d, D3D10DDI_HSHADER h)
{
   struct l5_shader *sh = (struct l5_shader *)h.pDrvPrivate;
   Device *dev = CastDevice(d);
   struct l5 *l = l5_of(dev);
   if (l->s[sh->stage].sh == sh)
      l->s[sh->stage].sh = NULL;
   if (dev->bound_vs == &sh->base)
      dev->bound_vs = NULL;
   if (sh->tgsi) {
      mw_t10.pfnDestroyShader(d, h);
      return;
   }
   l5_delete(dev->pipe, sh->stage, sh->base.handle);
   for (unsigned i = 0; i < sh->nvar; i++) {
      if (l->ds == sh->var[i].cso) {
         dev->pipe->bind_tes_state(dev->pipe, NULL);
         l->ds = NULL;
      }
      l5_delete(dev->pipe, sh->stage, sh->var[i].cso);
   }
   free(sh->code);
}

static void
l5_set_shader(D3D10DDI_HDEVICE d, D3D10DDI_HSHADER h, unsigned stage)
{
   Device *dev = CastDevice(d);
   struct pipe_context *pipe = dev->pipe;
   struct l5_stage *s = &l5_of(dev)->s[stage];
   struct l5_shader *sh = (struct l5_shader *)h.pDrvPrivate;
   s->sh = sh;
   s->dirty = DIRTY_ALL;
   void *cso = sh ? sh->base.handle : NULL;
   switch (stage) {
   case PIPE_SHADER_VERTEX:
      dev->bound_vs = sh ? &sh->base : NULL;
      pipe->bind_vs_state(pipe, cso ? cso : dev->empty_vs);
      break;
   case PIPE_SHADER_FRAGMENT:
      pipe->bind_fs_state(pipe, cso ? cso : dev->empty_fs);
      break;
   case PIPE_SHADER_GEOMETRY:
      if (sh && sh->tgsi) {
         mw_t10.pfnGsSetShader(d, h);
      } else {
         dev->bound_empty_gs = NULL;
         pipe->bind_gs_state(pipe, cso);
      }
      break;
   case PIPE_SHADER_COMPUTE:
      pipe->bind_compute_state(pipe, cso);
      break;
   default:
      break;
   }
}

static void
l5_views(D3D10DDI_HDEVICE d, unsigned stage, UINT at, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *v)
{
   struct l5_stage *s = &l5_of(CastDevice(d))->s[stage];
   for (UINT i = 0; i < n && at + i < L5_VIEWS; i++)
      s->srv[at + i] = (ShaderResourceView *)v[i].pDrvPrivate;
   s->dirty |= DIRTY_TEX | DIRTY_BUF;
}

static void
l5_samplers(D3D10DDI_HDEVICE d, unsigned stage, UINT at, UINT n, const D3D10DDI_HSAMPLER *v)
{
   struct l5_stage *s = &l5_of(CastDevice(d))->s[stage];
   for (UINT i = 0; i < n && at + i < 16; i++)
      s->samp[at + i] = CastPipeSamplerState(v[i]);
   s->dirty |= DIRTY_TEX;
}

static void
l5_cbs(D3D10DDI_HDEVICE d, unsigned stage, UINT at, UINT n, const D3D10DDI_HRESOURCE *b, const UINT *first, const UINT *num)
{
   struct l5_stage *s = &l5_of(CastDevice(d))->s[stage];
   for (UINT i = 0; i < n && at + i < L5_CBS; i++) {
      struct pipe_resource *r = CastPipeResource(b[i]);
      const unsigned size = r ? r->width0 : 0, off = first ? MIN2(first[i] * 16, size) : 0;
      s->cb[at + i].r = r;
      s->cb[at + i].off = off;
      s->cb[at + i].size = MIN2(num ? num[i] * 16 : 65536, size - off);
   }
   s->dirty |= DIRTY_CB;
}

#define L5_STAGE(x, st) \
static void APIENTRY l5_##x##_views(D3D10DDI_HDEVICE d, UINT at, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *v) { l5_views(d, st, at, n, v); } \
static void APIENTRY l5_##x##_samplers(D3D10DDI_HDEVICE d, UINT at, UINT n, const D3D10DDI_HSAMPLER *v) { l5_samplers(d, st, at, n, v); } \
static void APIENTRY l5_##x##_cbs(D3D10DDI_HDEVICE d, UINT at, UINT n, const D3D10DDI_HRESOURCE *b, const UINT *f, const UINT *c) { l5_cbs(d, st, at, n, b, f, c); } \
static void APIENTRY l5_##x##_shader(D3D10DDI_HDEVICE d, D3D10DDI_HSHADER h) { l5_set_shader(d, h, st); } \
static void APIENTRY l5_##x##_ifaces(D3D10DDI_HDEVICE d, D3D10DDI_HSHADER h, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) { l5_set_shader(d, h, st); }
L5_STAGE(vs, PIPE_SHADER_VERTEX)
L5_STAGE(ps, PIPE_SHADER_FRAGMENT)
L5_STAGE(gs, PIPE_SHADER_GEOMETRY)
L5_STAGE(hs, PIPE_SHADER_TESS_CTRL)
L5_STAGE(ds, PIPE_SHADER_TESS_EVAL)
L5_STAGE(cs, PIPE_SHADER_COMPUTE)

static void
l5_flush_stage(Device *dev, struct l5 *l, unsigned stage)
{
   struct pipe_context *pipe = dev->pipe;
   const enum pipe_shader_type st = (enum pipe_shader_type)stage;
   struct l5_stage *s = &l->s[stage];
   struct l5_shader *sh = s->sh;
   if (!sh || !s->dirty)
      return;
   const unsigned dirty = s->dirty;
   s->dirty = 0;
   const struct mw_sm5_map *m = &sh->map;

   if (dirty & DIRTY_CB) {
      const uint32_t used = sh->tgsi ? (1u << L5_CBS) - 1 : m->cbs;
      for (unsigned i = 0; i <= MW_ICB_SLOT; i++) {
         if (!(used & (1u << i)))
            continue;
         struct pipe_constant_buffer cb;
         memset(&cb, 0, sizeof cb);
         if (i == MW_ICB_SLOT) {
            cb.user_buffer = m->icb;
            cb.buffer_size = m->icb_dwords * 4;
         } else {
            cb.buffer = s->cb[i].size ? s->cb[i].r : NULL;
            cb.buffer_offset = s->cb[i].off;
            cb.buffer_size = s->cb[i].size;
         }
         pipe->set_constant_buffer(pipe, st, i, false, &cb);
      }
   }
   if (dirty & DIRTY_TEX) {
      struct pipe_sampler_view *v[32];
      void *p[32];
      const unsigned n = sh->tgsi ? 16 : m->ntex;
      for (unsigned i = 0; i < n; i++) {
         const unsigned t = sh->tgsi ? i : m->tex[i].t, k = sh->tgsi ? i : m->tex[i].s;
         ShaderResourceView *x = t < L5_VIEWS ? s->srv[t] : NULL;
         v[i] = x ? x->handle : NULL;
         p[i] = k < 16 && s->samp[k] ? s->samp[k] : l->no_sampler;
      }
      if (n || s->ntex) {
         pipe->set_sampler_views(pipe, st, 0, n, s->ntex > n ? s->ntex - n : 0, false, v);
         if (n)
            pipe->bind_sampler_states(pipe, st, 0, n, p);
      }
      s->ntex = n;
   }
   if (dirty & DIRTY_BUF) {
      struct l5_uav **uav = stage == PIPE_SHADER_COMPUTE ? l->cs : l->gfx;
      struct pipe_shader_buffer b[32];
      struct pipe_image_view im[32];
      unsigned write = 0;
      memset(b, 0, sizeof b);
      memset(im, 0, sizeof im);
      for (unsigned i = 0; i < m->nbuf; i++) {
         const unsigned r = m->buf[i].reg;
         if (m->buf[i].kind == MW_SRV) {
            const struct l5_buf *x = r < L5_VIEWS && s->srv[r] ? (const struct l5_buf *)((char *)s->srv[r] + L5_AT) : NULL;
            if (x && x->r) {
               b[i].buffer = x->r->resource;
               b[i].buffer_offset = x->off;
               b[i].buffer_size = x->size;
            }
            continue;
         }
         struct l5_uav *u = r < L5_UAVS ? uav[r] : NULL;
         if (!u)
            continue;
         if (m->buf[i].kind == MW_COUNTER) {
            b[i].buffer = u->counter;
            b[i].buffer_size = u->counter ? 4 : 0;
         } else if (!u->typed) {
            b[i].buffer = u->r->resource;
            b[i].buffer_offset = u->off;
            b[i].buffer_size = u->size;
         }
         if (b[i].buffer)
            write |= 1u << i;
      }
      for (unsigned i = 0; i < m->nimg; i++) {
         struct l5_uav *u = m->img[i] < L5_UAVS ? uav[m->img[i]] : NULL;
         if (u && u->typed) {
            im[i] = u->v;
            im[i].resource = u->r->resource;
         }
      }
      const unsigned nb = MAX2(m->nbuf, s->nbuf), ni = m->nimg;
      if (nb)
         pipe->set_shader_buffers(pipe, st, 0, nb, b, write);
      if (ni || s->nimg)
         pipe->set_shader_images(pipe, st, 0, ni, s->nimg > ni ? s->nimg - ni : 0, im);
      s->nbuf = m->nbuf;
      s->nimg = ni;
   }
}

static void
l5_tess(Device *dev, struct l5 *l)
{
   struct pipe_context *pipe = dev->pipe;
   struct l5_shader *hs = l->s[PIPE_SHADER_TESS_CTRL].sh, *ds = l->s[PIPE_SHADER_TESS_EVAL].sh;
   if (!hs || !ds || !hs->base.handle || !l->patch) {
      if (l->tess) {
         pipe->bind_tcs_state(pipe, NULL);
         pipe->bind_tes_state(pipe, NULL);
         l->tess = false;
         l->ds = NULL;
      }
      return;
   }
   void *cso = NULL;
   for (unsigned i = 0; i < ds->nvar && !cso; i++)
      if (ds->var[i].cp == hs->map.hs_cp && ds->var[i].spacing == hs->map.hs_spacing && ds->var[i].prim == hs->map.hs_prim &&
          ds->var[i].patch == hs->map.hs_patch)
         cso = ds->var[i].cso;
   if (!cso && ds->code) {
      const unsigned n = ds->nvar < ARRAY_SIZE(ds->var) ? ds->nvar++ : ARRAY_SIZE(ds->var) - 1;
      struct l5_variant *v = &ds->var[n];
      if (v->cso) {
         pipe->bind_tes_state(pipe, NULL);
         l5_delete(pipe, PIPE_SHADER_TESS_EVAL, v->cso);
      }
      v->cp = hs->map.hs_cp;
      v->spacing = hs->map.hs_spacing;
      v->prim = hs->map.hs_prim;
      v->patch = hs->map.hs_patch;
      cso = v->cso = l5_compile(dev, ds, &hs->map);
      l->s[PIPE_SHADER_TESS_EVAL].dirty = DIRTY_ALL;
      l->ds = NULL;
   }
   pipe->set_patch_vertices(pipe, l->patch);
   pipe->bind_tcs_state(pipe, hs->base.handle);
   if (cso != l->ds)
      pipe->bind_tes_state(pipe, cso);
   l->ds = cso;
   l->tess = true;
}

static bool
l5_ready(D3D10DDI_HDEVICE d)
{
   Device *dev = CastDevice(d);
   struct l5 *l = l5_of(dev);
   l5_tess(dev, l);
   if (l->patch && !l->tess) {
      MW_LOG_FIRST(5, "level 11: patches drawn without tessellation shaders");
      return false;
   }
   for (unsigned i = 0; i < PIPE_SHADER_COMPUTE; i++)
      l5_flush_stage(dev, l, i);
   return true;
}

static void APIENTRY l5_draw(D3D10DDI_HDEVICE d, UINT n, UINT at) { if (l5_ready(d)) mw_t10.pfnDraw(d, n, at); }
static void APIENTRY l5_draw_indexed(D3D10DDI_HDEVICE d, UINT n, UINT at, INT base) { if (l5_ready(d)) mw_t10.pfnDrawIndexed(d, n, at, base); }
static void APIENTRY l5_draw_inst(D3D10DDI_HDEVICE d, UINT n, UINT inst, UINT at, UINT iat) { if (l5_ready(d)) mw_t10.pfnDrawInstanced(d, n, inst, at, iat); }
static void APIENTRY l5_draw_auto(D3D10DDI_HDEVICE d) { if (l5_ready(d)) mw_t10.pfnDrawAuto(d); }

static void APIENTRY
l5_draw_indexed_inst(D3D10DDI_HDEVICE d, UINT n, UINT inst, UINT at, INT base, UINT iat)
{
   if (l5_ready(d))
      mw_t10.pfnDrawIndexedInstanced(d, n, inst, at, base, iat);
}

static void
l5_draw_from(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE args, UINT off, bool indexed)
{
   Device *dev = CastDevice(d);
   if (!CastPipeResource(args) || (indexed && !dev->index_buffer) || !l5_ready(d))
      return;
   mw_t10.pfnDraw(d, 0, 0);
   struct pipe_draw_info info;
   struct pipe_draw_start_count_bias draw;
   struct pipe_draw_indirect_info ind;
   util_draw_init_info(&info);
   memset(&draw, 0, sizeof draw);
   memset(&ind, 0, sizeof ind);
   info.mode = dev->primitive;
   if (indexed) {
      info.index_size = dev->index_size;
      info.index.resource = dev->index_buffer;
      info.primitive_restart = true;
      info.restart_index = dev->restart_index;
      draw.start = dev->ib_offset / dev->index_size;
      if (dev->ib_offset)
         MW_LOG_FIRST(3, "level 11: indirect draw with an index buffer offset of %u", dev->ib_offset);
   }
   ind.buffer = CastPipeResource(args);
   ind.offset = off;
   ind.stride = indexed ? 20 : 16;
   ind.draw_count = 1;
   dev->pipe->draw_vbo(dev->pipe, &info, 0, &ind, &draw, 1);
}
static void APIENTRY l5_draw_ind(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT off) { l5_draw_from(d, r, off, false); }
static void APIENTRY l5_draw_indexed_ind(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT off) { l5_draw_from(d, r, off, true); }

static void APIENTRY
l5_topology(D3D10DDI_HDEVICE d, D3D10_DDI_PRIMITIVE_TOPOLOGY t)
{
   Device *dev = CastDevice(d);
   struct l5 *l = l5_of(dev);
   l->patch = (unsigned)t >= 33 && (unsigned)t <= 64 ? (unsigned)t - 32 : 0;
   if (l->patch)
      dev->primitive = MESA_PRIM_PATCHES;
   else
      mw_t10.pfnIaSetTopology(d, t);
}

static void
l5_launch(D3D10DDI_HDEVICE d, UINT x, UINT y, UINT z, struct pipe_resource *from, UINT off)
{
   mw_fb_settle(CastDevice(d));
   Device *dev = CastDevice(d);
   struct l5 *l = l5_of(dev);
   struct l5_shader *sh = l->s[PIPE_SHADER_COMPUTE].sh;
   if (!sh || !sh->base.handle || (!from && !(x && y && z)))
      return;
   l5_flush_stage(dev, l, PIPE_SHADER_COMPUTE);
   struct pipe_grid_info g;
   memset(&g, 0, sizeof g);
   g.work_dim = 3;
   for (unsigned i = 0; i < 3; i++)
      g.block[i] = sh->map.group[i];
   g.grid[0] = x;
   g.grid[1] = y;
   g.grid[2] = z;
   g.indirect = from;
   g.indirect_offset = off;
   dev->pipe->launch_grid(dev->pipe, &g);
}
static void APIENTRY l5_dispatch(D3D10DDI_HDEVICE d, UINT x, UINT y, UINT z) { l5_launch(d, x, y, z, NULL, 0); }
static void APIENTRY l5_dispatch_ind(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT off)
{
   if (CastPipeResource(r))
      l5_launch(d, 0, 0, 0, CastPipeResource(r), off);
}

static void APIENTRY
l5_res(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATERESOURCE *a, D3D10DDI_HRESOURCE h, D3D10DDI_HRTRESOURCE rt)
{
   mw11_res(d, a, h, rt);
   CastResource(h)->mw_stride = a->ByteStride;
}

static SIZE_T APIENTRY l5_srv_size(void) { return L5_AT + sizeof(struct l5_buf); }

static void APIENTRY
l5_srv(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATESHADERRESOURCEVIEW *a, D3D10DDI_HSHADERRESOURCEVIEW h,
       D3D10DDI_HRTSHADERRESOURCEVIEW rt)
{
   STATIC_ASSERT(sizeof(ShaderResourceView) <= L5_AT);
   memset(h.pDrvPrivate, 0, L5_AT + sizeof(struct l5_buf));
   const bool ex = a->ResourceDimension == D3D11DDIRESOURCE_BUFFEREX;
   if (ex || a->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
      const bool raw = ex && (a->BufferEx.Flags & 1);
      if (raw || a->Format == DXGI_FORMAT_UNKNOWN) {
         struct l5_buf *b = (struct l5_buf *)((char *)h.pDrvPrivate + L5_AT);
         b->r = CastResource(a->hDrvResource);
         const unsigned stride = raw ? 4 : MAX2(b->r->mw_stride, 4u);
         b->off = (ex ? a->BufferEx.FirstElement : a->Buffer.FirstElement) * stride;
         b->size = (ex ? a->BufferEx.NumElements : a->Buffer.NumElements) * stride;
         return;
      }
   }
   mw11_srv(d, a, h, rt);
}

static SIZE_T APIENTRY l5_uav_size(void) { return sizeof(struct l5_uav); }

static void APIENTRY
l5_uav_create(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *a, D3D11DDI_HUNORDEREDACCESSVIEW h, void *rt)
{
   struct pipe_context *pipe = CastDevice(d)->pipe;
   struct l5_uav *u = (struct l5_uav *)h.pDrvPrivate;
   memset(u, 0, sizeof *u);
   u->r = CastResource(a->hDrvResource);
   const enum pipe_format f = a->Format == DXGI_FORMAT_UNKNOWN ? PIPE_FORMAT_NONE : FormatTranslate(a->Format, false);
   u->v.resource = u->r->resource;
   u->v.format = f;
   u->v.access = u->v.shader_access = PIPE_IMAGE_ACCESS_READ_WRITE;
   u->typed = true;
   switch ((int)a->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER: {
      const bool raw = a->Buffer.Flags & 1;
      u->typed = !raw && a->Format != DXGI_FORMAT_UNKNOWN;
      const unsigned stride = raw ? 4 : u->typed ? util_format_get_blocksize(f) : MAX2(u->r->mw_stride, 4u);
      u->off = u->v.u.buf.offset = a->Buffer.FirstElement * stride;
      u->size = u->v.u.buf.size = a->Buffer.NumElements * stride;
      if (a->Buffer.Flags & 6) {
         const uint32_t zero = 0;
         u->counter = pipe_buffer_create(pipe->screen, PIPE_BIND_SHADER_BUFFER, PIPE_USAGE_DEFAULT, 16);
         if (u->counter)
            pipe_buffer_write(pipe, u->counter, 0, 4, &zero);
      }
      break;
   }
   case D3D10DDIRESOURCE_TEXTURE1D:
      u->v.u.tex.level = a->Tex1D.MipSlice;
      u->v.u.tex.first_layer = a->Tex1D.FirstArraySlice;
      u->v.u.tex.last_layer = a->Tex1D.FirstArraySlice + a->Tex1D.ArraySize - 1;
      u->v.u.tex.single_layer_view = a->Tex1D.ArraySize == 1 && u->r->resource->array_size > 1;
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      u->v.u.tex.level = a->Tex3D.MipSlice;
      u->v.u.tex.last_layer = u_minify(u->r->resource->depth0, a->Tex3D.MipSlice) - 1;
      break;
   default:
      u->v.u.tex.level = a->Tex2D.MipSlice;
      u->v.u.tex.first_layer = a->Tex2D.FirstArraySlice;
      u->v.u.tex.last_layer = a->Tex2D.FirstArraySlice + a->Tex2D.ArraySize - 1;
      u->v.u.tex.single_layer_view = a->Tex2D.ArraySize == 1 && u->r->resource->array_size > 1;
   }
}

static void APIENTRY
l5_uav_destroy(D3D10DDI_HDEVICE d, D3D11DDI_HUNORDEREDACCESSVIEW h)
{
   struct l5_uav *u = (struct l5_uav *)h.pDrvPrivate;
   struct l5 *l = l5_of(CastDevice(d));
   for (unsigned i = 0; i < L5_UAVS; i++) {
      if (l->gfx[i] == u)
         l->gfx[i] = NULL;
      if (l->cs[i] == u)
         l->cs[i] = NULL;
   }
   pipe_resource_reference(&u->counter, NULL);
}

static void
l5_uav_put(Device *dev, struct l5_uav **slot, D3D11DDI_HUNORDEREDACCESSVIEW h, UINT count)
{
   struct l5_uav *u = *slot = (struct l5_uav *)h.pDrvPrivate;
   if (u && u->counter && count != ~0u)
      pipe_buffer_write(dev->pipe, u->counter, 0, 4, &count);
}

static void APIENTRY
l5_cs_uavs(D3D10DDI_HDEVICE d, UINT at, UINT n, const D3D11DDI_HUNORDEREDACCESSVIEW *u, const UINT *counts)
{
   struct l5 *l = l5_of(CastDevice(d));
   for (UINT i = 0; i < n && at + i < L5_UAVS; i++)
      l5_uav_put(CastDevice(d), &l->cs[at + i], u[i], counts ? counts[i] : ~0u);
   l->s[PIPE_SHADER_COMPUTE].dirty |= DIRTY_BUF;
}

static void APIENTRY
l5_targets(D3D10DDI_HDEVICE d, const D3D10DDI_HRENDERTARGETVIEW *v, UINT n, UINT clear, D3D10DDI_HDEPTHSTENCILVIEW z,
           const D3D11DDI_HUNORDEREDACCESSVIEW *u, const UINT *counts, UINT ustart, UINT nu, UINT rstart, UINT rsize)
{
   Device *dev = CastDevice(d);
   struct l5 *l = l5_of(dev);
   mw_t10.pfnSetRenderTargets(d, v, n, clear, z);
   bool changed = false;
   for (UINT i = 0; i < L5_UAVS; i++) {
      struct l5_uav *was = l->gfx[i];
      if (u && i >= ustart && i < ustart + nu)
         l5_uav_put(dev, &l->gfx[i], u[i - ustart], counts ? counts[i - ustart] : ~0u);
      else
         l->gfx[i] = NULL;
      changed |= was != l->gfx[i];
   }
   if (changed)
      for (unsigned i = 0; i < PIPE_SHADER_COMPUTE; i++)
         l->s[i].dirty |= DIRTY_BUF;
}

static void
l5_uav_clear(D3D10DDI_HDEVICE d, D3D11DDI_HUNORDEREDACCESSVIEW h, const uint32_t val[4], bool fp)
{
   mw_fb_settle(CastDevice(d));
   struct pipe_context *pipe = CastDevice(d)->pipe;
   struct l5_uav *u = (struct l5_uav *)h.pDrvPrivate;
   uint32_t out[4] = { val[0], val[0], val[0], val[0] };
   unsigned size = 4;
   if (u->typed) {
      size = util_format_get_blocksize(u->v.format);
      if (fp || util_format_is_pure_integer(u->v.format)) {
         util_format_pack_rgba(u->v.format, out, val, 1);
      } else {
         const struct util_format_description *f = util_format_description(u->v.format);
         memset(out, 0, sizeof out);
         for (unsigned i = 0; i < 4; i++) {
            const unsigned c = f->swizzle[i];
            if (c >= f->nr_channels)
               continue;
            const unsigned at = f->channel[c].shift, n = f->channel[c].size;
            out[at / 32] |= (n < 32 ? val[i] & ((1u << n) - 1) : val[i]) << (at % 32);
         }
      }
   }
   if (u->r->resource->target == PIPE_BUFFER) {
      const unsigned off = u->off, len = MIN2(u->size, u->r->resource->width0 - MIN2(off, u->r->resource->width0));
      if (len)
         pipe->clear_buffer(pipe, u->r->resource, off, len - len % size, out, size);
      return;
   }
   struct pipe_box box;
   const unsigned lv = u->v.u.tex.level;
   memset(&box, 0, sizeof box);
   box.width = u_minify(u->r->resource->width0, lv);
   box.height = u_minify(u->r->resource->height0, lv);
   box.z = u->v.u.tex.first_layer;
   box.depth = u->v.u.tex.last_layer - u->v.u.tex.first_layer + 1;
   if (u->r->resource->target == PIPE_TEXTURE_1D_ARRAY) {
      box.y = 0;
      box.height = 1;
   }
   pipe->clear_texture(pipe, u->r->resource, lv, &box, out);
}
static void APIENTRY l5_uav_clear_uint(D3D10DDI_HDEVICE d, D3D11DDI_HUNORDEREDACCESSVIEW h, const UINT c[4]) { l5_uav_clear(d, h, (const uint32_t *)c, false); }
static void APIENTRY l5_uav_clear_float(D3D10DDI_HDEVICE d, D3D11DDI_HUNORDEREDACCESSVIEW h, const FLOAT c[4])
{
   uint32_t v[4];
   memcpy(v, c, sizeof v);
   l5_uav_clear(d, h, v, true);
}

static void APIENTRY
l5_copy_count(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, UINT off, D3D11DDI_HUNORDEREDACCESSVIEW h)
{
   struct pipe_context *pipe = CastDevice(d)->pipe;
   struct l5_uav *u = (struct l5_uav *)h.pDrvPrivate;
   struct pipe_box box;
   if (!u || !u->counter || !CastPipeResource(dst))
      return;
   u_box_1d(0, 4, &box);
   pipe->resource_copy_region(pipe, CastPipeResource(dst), 0, off, 0, 0, u->counter, 0, &box);
}

static void APIENTRY
l5_format(D3D10DDI_HDEVICE d, DXGI_FORMAT f, UINT *caps)
{
   mw11_format(d, f, caps);
   if (f == DXGI_FORMAT_NV12 || *caps & 0x80000000)
      return;
   struct pipe_screen *screen = CastDevice(d)->pipe->screen;
   const enum pipe_format p = FormatTranslate(f, false);
   if (p == PIPE_FORMAT_NONE)
      return;
   if (screen->is_format_supported(screen, p, PIPE_BUFFER, 0, 0, PIPE_BIND_VERTEX_BUFFER))
      *caps |= 0x100;
   if (screen->is_format_supported(screen, p, PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_SHADER_IMAGE))
      *caps |= 0x200;
   if (screen->is_format_supported(screen, p, PIPE_BUFFER, 0, 0, PIPE_BIND_SAMPLER_VIEW))
      *caps |= 0x400;
   if (*caps & 1)
      *caps |= 0x4000;
}

static void APIENTRY
l5_device_destroy(D3D10DDI_HDEVICE d)
{
   Device *dev = CastDevice(d);
   struct l5 *l = dev->l5;
   if (l) {
      if (l->tess) {
         dev->pipe->bind_tcs_state(dev->pipe, NULL);
         dev->pipe->bind_tes_state(dev->pipe, NULL);
      }
      dev->pipe->delete_sampler_state(dev->pipe, l->no_sampler);
      dev->l5 = NULL;
      free(l);
   }
   mw_t10.pfnDestroyDevice(d);
}

static void
l5_fill(D3D11_1DDI_DEVICEFUNCS *f)
{
#define P(field, fn) *(void **)&f->field = (void *)fn
#define ST(X, x) P(pfn##X##SetShaderResources, l5_##x##_views); P(pfn##X##SetSamplers, l5_##x##_samplers); \
   P(pfn##X##SetConstantBuffers, l5_##x##_cbs); P(pfn##X##SetShader, l5_##x##_shader); P(pfn##X##SetShaderWithIfaces, l5_##x##_ifaces)
   ST(Vs, vs); ST(Ps, ps); ST(Gs, gs); ST(Hs, hs); ST(Ds, ds); ST(Cs, cs);
   P(pfnCalcPrivateShaderSize, l5_shader_size);
   P(pfnCalcPrivateGeometryShaderWithStreamOutput, l5_shader_size);
   P(pfnCalcPrivateTessellationShaderSize, l5_shader_size);
   P(pfnCreateVertexShader, l5_create_vs);
   P(pfnCreatePixelShader, l5_create_ps);
   P(pfnCreateGeometryShader, l5_create_gs);
   P(pfnCreateGeometryShaderWithStreamOutput, l5_create_so);
   P(pfnCreateHullShader, l5_create_hs);
   P(pfnCreateDomainShader, l5_create_ds);
   P(pfnCreateComputeShader, l5_create_cs);
   P(pfnDestroyShader, l5_destroy_shader);
   P(pfnDraw, l5_draw);
   P(pfnDrawIndexed, l5_draw_indexed);
   P(pfnDrawInstanced, l5_draw_inst);
   P(pfnDrawIndexedInstanced, l5_draw_indexed_inst);
   P(pfnDrawAuto, l5_draw_auto);
   P(pfnDrawInstancedIndirect, l5_draw_ind);
   P(pfnDrawIndexedInstancedIndirect, l5_draw_indexed_ind);
   P(pfnIaSetTopology, l5_topology);
   P(pfnDispatch, l5_dispatch);
   P(pfnDispatchIndirect, l5_dispatch_ind);
   P(pfnCreateResource, l5_res);
   P(pfnCalcPrivateShaderResourceViewSize, l5_srv_size);
   P(pfnCreateShaderResourceView, l5_srv);
   P(pfnCalcPrivateUnorderedAccessViewSize, l5_uav_size);
   P(pfnCreateUnorderedAccessView, l5_uav_create);
   P(pfnDestroyUnorderedAccessView, l5_uav_destroy);
   P(pfnCsSetUnorderedAccessViews, l5_cs_uavs);
   P(pfnSetRenderTargets, l5_targets);
   P(pfnClearUnorderedAccessViewUint, l5_uav_clear_uint);
   P(pfnClearUnorderedAccessViewFloat, l5_uav_clear_float);
   P(pfnCopyStructureCount, l5_copy_count);
   P(pfnCheckFormatSupport, l5_format);
   P(pfnDestroyDevice, l5_device_destroy);
#undef ST
#undef P
}
