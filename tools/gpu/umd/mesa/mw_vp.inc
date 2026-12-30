/* SPDX-License-Identifier: MIT */
#include "mw_zinkvp.h"
#include "tgsi/tgsi_text.h"
#include "tgsi/tgsi_parse.h"
#include "util/u_sampler.h"
#include "util/u_surface.h"
#include "util/format/u_format.h"

struct vp_rect { BOOL on; RECT r; };
struct vp_proc {
   void *vs, *fs[2], *blend, *dsa, *rast, *velems, *smp;
   struct vp_rect target, from, to;
   D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE in, out;
   D3D11_1DDI_VIDEO_COLOR back;
   BOOL back_yuv;
   unsigned turn;
   bool said;
};
struct vp_view { D3D10DDI_HRESOURCE res; unsigned level, slice; };

static const char vp_vs[] =
   "VERT\n"
   "DCL SV[0], VERTEXID\n"
   "DCL OUT[0], POSITION\n"
   "DCL OUT[1], GENERIC[0]\n"
   "DCL TEMP[0]\n"
   "IMM[0] UINT32 {1, 1, 0, 0}\n"
   "IMM[1] FLT32 {2.0, -1.0, 0.0, 1.0}\n"
   "AND TEMP[0].x, SV[0].xxxx, IMM[0].xxxx\n"
   "USHR TEMP[0].y, SV[0].xxxx, IMM[0].xxxx\n"
   "U2F TEMP[0].xy, TEMP[0].xyyy\n"
   "MAD OUT[0].xy, TEMP[0].xyyy, IMM[1].xxxx, IMM[1].yyyy\n"
   "MOV OUT[0].zw, IMM[1].zzzw\n"
   "MOV OUT[1].xy, TEMP[0].xyyy\n"
   "MOV OUT[1].zw, IMM[1].zzzw\n"
   "END\n";

#define VP_FS(more_decl, more_tex) \
   "FRAG\n" \
   "DCL IN[0], GENERIC[0], LINEAR\n" \
   "DCL OUT[0], COLOR\n" \
   "DCL SAMP[0]\n" \
   "DCL SVIEW[0], 2D, FLOAT\n" more_decl \
   "DCL CONST[0][0..7]\n" \
   "DCL TEMP[0..2]\n" \
   "IMM[0] FLT32 {1.0, 0.0, 0.0, 0.0}\n" \
   "MAD TEMP[0], CONST[0][1].xyxy, IN[0].xxxx, CONST[0][0].xyxy\n" \
   "MAD TEMP[0], CONST[0][2].xyxy, IN[0].yyyy, TEMP[0]\n" \
   "MAX TEMP[0], TEMP[0], CONST[0][3]\n" \
   "MIN TEMP[0], TEMP[0], CONST[0][4]\n" \
   "TEX TEMP[1], TEMP[0].xyyy, SAMP[0], 2D\n" more_tex \
   "MOV TEMP[1].w, IMM[0].xxxx\n" \
   "DP4 OUT[0].x, TEMP[1], CONST[0][5]\n" \
   "DP4 OUT[0].y, TEMP[1], CONST[0][6]\n" \
   "DP4 OUT[0].z, TEMP[1], CONST[0][7]\n" \
   "MOV OUT[0].w, IMM[0].xxxx\n" \
   "END\n"
static const char vp_fs_rgb[] = VP_FS("", "");
static const char vp_fs_nv12[] = VP_FS("DCL SAMP[1]\nDCL SVIEW[1], 2D, FLOAT\n",
                                       "TEX TEMP[2], TEMP[0].zwww, SAMP[1], 2D\nMOV TEMP[1].yz, TEMP[2].xxyy\n");

static void *
vp_shader(struct pipe_context *pipe, const char *text, bool vertex)
{
   struct tgsi_token tokens[512];
   struct pipe_shader_state s;
   memset(&s, 0, sizeof s);
   if (!tgsi_text_translate(text, tokens, ARRAY_SIZE(tokens))) {
      mw_log("video processor: a shader wasn't understood");
      return NULL;
   }
   pipe_shader_state_from_tgsi(&s, tokens);
   return vertex ? pipe->create_vs_state(pipe, &s) : pipe->create_fs_state(pipe, &s);
}

static inline struct vp_proc *vp_of(D3D11_1DDI_HVIDEOPROCESSOR h) { return (struct vp_proc *)h.pDrvPrivate; }

static SIZE_T APIENTRY vp_enum_size(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *a) { return 16; }
static HRESULT APIENTRY
vp_enum(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *a, D3D11_1DDI_HVIDEOPROCESSORENUM h, D3D11_1DDI_HRTVIDEOPROCESSORENUM rt)
{
   return S_OK;
}

static bool
vp_rgb(DXGI_FORMAT f)
{
   return f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_B8G8R8X8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM ||
          f == DXGI_FORMAT_R10G10B10A2_UNORM || f == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

static void APIENTRY
vp_format(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSORENUM h, DXGI_FORMAT f, UINT *caps)
{
   *caps = f == DXGI_FORMAT_NV12 ? 1 : vp_rgb(f) ? 3 : 0;
}

static void APIENTRY
vp_caps(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSORENUM h, D3D11_1DDI_VIDEO_PROCESSOR_CAPS *c)
{
   memset(c, 0, sizeof *c);
   c->DeviceCaps = 0x4 | 0x8 | 0x10;
   c->FeatureCaps = 0x40;
   c->RateConversionCapsCount = 1;
   c->MaxInputStreams = c->MaxStreamStates = 1;
}

static void APIENTRY
vp_rate(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSORENUM h, UINT i, D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *c)
{
   memset(c, 0, sizeof *c);
}

static SIZE_T APIENTRY vp_size(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *a) { return sizeof(struct vp_proc); }

static void APIENTRY
vp_destroy(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h)
{
   struct vp_proc *p = vp_of(h);
   struct pipe_context *pipe = CastPipeContext(d);
   if (p->vs) pipe->delete_vs_state(pipe, p->vs);
   for (unsigned i = 0; i < 2; i++)
      if (p->fs[i]) pipe->delete_fs_state(pipe, p->fs[i]);
   if (p->blend) pipe->delete_blend_state(pipe, p->blend);
   if (p->dsa) pipe->delete_depth_stencil_alpha_state(pipe, p->dsa);
   if (p->rast) pipe->delete_rasterizer_state(pipe, p->rast);
   if (p->velems) pipe->delete_vertex_elements_state(pipe, p->velems);
   if (p->smp) pipe->delete_sampler_state(pipe, p->smp);
   memset(p, 0, sizeof *p);
}

static HRESULT APIENTRY
vp_create(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *a, D3D11_1DDI_HVIDEOPROCESSOR h, D3D11_1DDI_HRTVIDEOPROCESSOR rt)
{
   struct vp_proc *p = vp_of(h);
   struct pipe_context *pipe = CastPipeContext(d);
   struct pipe_blend_state blend;
   struct pipe_depth_stencil_alpha_state dsa;
   struct pipe_rasterizer_state rast;
   struct pipe_sampler_state smp;
   memset(p, 0, sizeof *p);
   memset(&blend, 0, sizeof blend);
   memset(&dsa, 0, sizeof dsa);
   memset(&rast, 0, sizeof rast);
   memset(&smp, 0, sizeof smp);
   blend.rt[0].colormask = PIPE_MASK_RGBA;
   rast.cull_face = PIPE_FACE_NONE;
   rast.fill_front = rast.fill_back = PIPE_POLYGON_MODE_FILL;
   rast.half_pixel_center = rast.bottom_edge_rule = 1;
   rast.depth_clip_near = rast.depth_clip_far = rast.clip_halfz = 1;
   rast.scissor = 1;
   rast.line_width = rast.point_size = 1.0f;
   smp.wrap_s = smp.wrap_t = smp.wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   smp.min_img_filter = smp.mag_img_filter = PIPE_TEX_FILTER_LINEAR;
   smp.min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
   p->vs = vp_shader(pipe, vp_vs, true);
   p->fs[0] = vp_shader(pipe, vp_fs_rgb, false);
   p->fs[1] = vp_shader(pipe, vp_fs_nv12, false);
   p->blend = pipe->create_blend_state(pipe, &blend);
   p->dsa = pipe->create_depth_stencil_alpha_state(pipe, &dsa);
   p->rast = pipe->create_rasterizer_state(pipe, &rast);
   p->velems = pipe->create_vertex_elements_state(pipe, 0, NULL);
   p->smp = pipe->create_sampler_state(pipe, &smp);
   p->back.RGBA.A = 1.0f;
   if (!p->vs || !p->fs[0] || !p->fs[1]) {
      vp_destroy(d, h);
      return E_FAIL;
   }
   return S_OK;
}

static void
vp_set(struct vp_rect *to, BOOL on, const RECT *r)
{
   to->on = on && r;
   if (to->on)
      to->r = *r;
}
static void APIENTRY vp_target(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, BOOL on, const RECT *r) { vp_set(&vp_of(h)->target, on, r); }
static void APIENTRY vp_from(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, UINT s, BOOL on, const RECT *r) { if (!s) vp_set(&vp_of(h)->from, on, r); }
static void APIENTRY vp_to(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, UINT s, BOOL on, const RECT *r) { if (!s) vp_set(&vp_of(h)->to, on, r); }
static void APIENTRY
vp_back(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, BOOL yuv, const D3D11_1DDI_VIDEO_COLOR *c)
{
   vp_of(h)->back = *c;
   vp_of(h)->back_yuv = yuv;
}
static void APIENTRY vp_out_space(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *c) { vp_of(h)->out = *c; }
static void APIENTRY vp_in_space(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, UINT s, const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *c) { if (!s) vp_of(h)->in = *c; }
static void APIENTRY vp_turn(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, UINT s, BOOL on, D3D11_1DDI_VIDEO_PROCESSOR_ROTATION r) { if (!s) vp_of(h)->turn = on ? (unsigned)r & 3 : 0; }

static SIZE_T APIENTRY vp_in_size(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *a) { return sizeof(struct vp_view); }
static HRESULT APIENTRY
vp_in(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *a, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW h, D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW rt)
{
   struct vp_view *v = (struct vp_view *)h.pDrvPrivate;
   v->res = a->hDrvResource;
   v->level = a->MipSlice;
   v->slice = a->FirstArraySlice;
   return S_OK;
}

static SIZE_T APIENTRY vp_ov_size(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *a) { return sizeof(struct vp_view); }
static HRESULT APIENTRY
vp_ov(D3D10DDI_HDEVICE d, const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *a, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW h, D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW rt)
{
   struct vp_view *v = (struct vp_view *)h.pDrvPrivate;
   if (mw_is_nv12(a->hDrvResource))
      return E_INVALIDARG;
   v->res = a->hDrvResource;
   v->level = a->MipSlice;
   v->slice = a->FirstArraySlice;
   return S_OK;
}

static void
vp_matrix(const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *in, const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *out, bool yuv, float m[3][4])
{
   const bool full = in->Nominal_Range == D3D11_1DDI_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
   const float kr = in->YCbCr_Matrix ? 0.2126f : 0.299f, kb = in->YCbCr_Matrix ? 0.0722f : 0.114f, kg = 1 - kr - kb;
   const float ys = full ? 1 : 255 / 219.0f, cs = full ? 1 : 255 / 224.0f, yo = full ? 0 : 16 / 255.0f, co = 128 / 255.0f;
   memset(m, 0, 12 * sizeof(float));
   if (yuv) {
      m[0][2] = 2 * (1 - kr) * cs;
      m[1][1] = -2 * kb * (1 - kb) / kg * cs;
      m[1][2] = -2 * kr * (1 - kr) / kg * cs;
      m[2][1] = 2 * (1 - kb) * cs;
      for (unsigned i = 0; i < 3; i++) {
         m[i][0] = ys;
         m[i][3] = -ys * yo - co * (m[i][1] + m[i][2]);
      }
   } else {
      for (unsigned i = 0; i < 3; i++) {
         m[i][i] = in->RGB_Range ? 255 / 219.0f : 1;
         m[i][3] = in->RGB_Range ? -16 / 219.0f : 0;
      }
   }
   if (out->RGB_Range)
      for (unsigned i = 0; i < 3; i++) {
         for (unsigned k = 0; k < 4; k++) m[i][k] *= 219 / 255.0f;
         m[i][3] += 16 / 255.0f;
      }
}

static struct pipe_sampler_view *
vp_sampler_view(struct pipe_context *pipe, struct pipe_resource *r, unsigned level, unsigned slice)
{
   struct pipe_sampler_view t;
   u_sampler_view_default_template(&t, r, util_format_linear(r->format));
   t.target = PIPE_TEXTURE_2D;
   t.u.tex.first_level = t.u.tex.last_level = level;
   t.u.tex.first_layer = t.u.tex.last_layer = slice;
   return pipe->create_sampler_view(pipe, r, &t);
}

static HRESULT APIENTRY
vp_blt(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSOR h, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hout, UINT frame, UINT n,
       const D3D11_1DDI_VIDEO_PROCESSOR_STREAM *s)
{
   Device *dev = CastDevice(d);
   struct pipe_context *pipe = dev->pipe;
   struct vp_proc *p = vp_of(h);
   const struct vp_view *o = (const struct vp_view *)hout.pDrvPrivate;
   struct pipe_resource *dst = CastPipeResource(o->res);
   struct pipe_surface t, *surf;
   if (!dst)
      return E_INVALIDARG;
   u_surface_default_template(&t, dst);
   t.format = util_format_linear(dst->format);
   t.u.tex.level = o->level;
   t.u.tex.first_layer = t.u.tex.last_layer = o->slice;
   if (!(surf = pipe->create_surface(pipe, dst, &t)))
      return E_OUTOFMEMORY;
   const LONG w = surf->width, ht = surf->height;
   const RECT all = { 0, 0, w, ht };
   RECT tr = p->target.on ? p->target.r : all, to = p->to.on ? p->to.r : all;
   tr.left = CLAMP(tr.left, 0, w); tr.right = CLAMP(tr.right, tr.left, w);
   tr.top = CLAMP(tr.top, 0, ht); tr.bottom = CLAMP(tr.bottom, tr.top, ht);

   const struct vp_view *in = n && s && s->Enable ? (const struct vp_view *)s->hInputSurface.pDrvPrivate : NULL;
   struct pipe_resource *src = in ? CastPipeResource(in->res) : NULL;
   const bool nv = src && mw_is_nv12(in->res);
   if (!src || to.left > tr.left || to.top > tr.top || to.right < tr.right || to.bottom < tr.bottom) {
      union pipe_color_union c;
      c.f[0] = p->back.RGBA.R; c.f[1] = p->back.RGBA.G; c.f[2] = p->back.RGBA.B; c.f[3] = 1.0f;
      if (p->back_yuv) {
         float m[3][4];
         vp_matrix(&p->in, &p->out, true, m);
         for (unsigned i = 0; i < 3; i++)
            c.f[i] = CLAMP(m[i][0] * p->back.YCbCr.Y + m[i][1] * p->back.YCbCr.Cb + m[i][2] * p->back.YCbCr.Cr + m[i][3], 0.0f, 1.0f);
      }
      if (tr.right > tr.left && tr.bottom > tr.top)
         pipe->clear_render_target(pipe, surf, &c, tr.left, tr.top, tr.right - tr.left, tr.bottom - tr.top, false);
   }

   if (src && to.right > to.left && to.bottom > to.top) {
      struct mw_zink_rect r;
      float c[8][4];
      memset(&r, 0, sizeof r);
      memset(c, 0, sizeof c);
      r.n = nv ? 2 : 1;
      r.views[0] = vp_sampler_view(pipe, src, in->level, in->slice);
      if (nv)
         r.views[1] = vp_sampler_view(pipe, CastPipeResource(mw_uv(in->res)), 0, in->slice);
      r.samplers[0] = r.samplers[1] = p->smp;
      const float sw = (float)u_minify(src->width0, in->level), sh = (float)u_minify(src->height0, in->level);
      const RECT whole = { 0, 0, (LONG)sw, (LONG)sh }, f = p->from.on ? p->from.r : whole;
      const float x0 = f.left / sw, y0 = f.top / sh, dx = (f.right - f.left) / sw, dy = (f.bottom - f.top) / sh;
      switch (p->turn) {
      default: c[0][0] = x0;      c[0][1] = y0;      c[1][0] = dx;  c[2][1] = dy;  break;
      case 1:  c[0][0] = x0;      c[0][1] = y0 + dy; c[1][1] = -dy; c[2][0] = dx;  break;
      case 2:  c[0][0] = x0 + dx; c[0][1] = y0 + dy; c[1][0] = -dx; c[2][1] = -dy; break;
      case 3:  c[0][0] = x0 + dx; c[0][1] = y0;      c[1][1] = dy;  c[2][0] = -dx; break;
      }
      for (unsigned i = 0; i < 2; i++) {
         c[3][2 * i] = x0 + (0.5f + 0.5f * i) / sw;      c[3][2 * i + 1] = y0 + (0.5f + 0.5f * i) / sh;
         c[4][2 * i] = x0 + dx - (0.5f + 0.5f * i) / sw; c[4][2 * i + 1] = y0 + dy - (0.5f + 0.5f * i) / sh;
      }
      vp_matrix(&p->in, &p->out, nv, &c[5]);
      r.dst = surf;
      r.x0 = (float)to.left; r.y0 = (float)to.top; r.x1 = (float)to.right; r.y1 = (float)to.bottom;
      r.scissor.minx = tr.left; r.scissor.miny = tr.top; r.scissor.maxx = tr.right; r.scissor.maxy = tr.bottom;
      r.vs = p->vs; r.fs = p->fs[nv]; r.blend = p->blend; r.dsa = p->dsa; r.rast = p->rast; r.velems = p->velems;
      r.constants = c;
      r.constants_size = sizeof c;
      if (!p->said) {
         p->said = true;
         mw_log("video processor: %s %ux%u (%d,%d-%d,%d) into %ux%u (%d,%d-%d,%d), matrix %u range %u, turned %u",
                nv ? "NV12" : "RGB", src->width0, src->height0, (int)f.left, (int)f.top, (int)f.right, (int)f.bottom,
                (unsigned)w, (unsigned)ht, (int)to.left, (int)to.top, (int)to.right, (int)to.bottom,
                p->in.YCbCr_Matrix, p->in.Nominal_Range, p->turn);
      }
      if (r.views[0] && (!nv || r.views[1]))
         mw_zink_rect(pipe, &r);
      pipe_sampler_view_reference(&r.views[0], NULL);
      pipe_sampler_view_reference(&r.views[1], NULL);
   }
   pipe_surface_reference(&surf, NULL);
   dev->mw_dirty = 2;
   return S_OK;
}

static void
vp_fill(D3D11_1DDI_VIDEODEVICEFUNCS *f)
{
   f->pfnCalcPrivateVideoProcessorEnumSize = vp_enum_size;
   f->pfnCreateVideoProcessorEnum = vp_enum;
   f->pfnCheckVideoProcessorFormat = vp_format;
   f->pfnGetVideoProcessorCaps = vp_caps;
   f->pfnGetVideoProcessorRateConversionCaps = vp_rate;
   f->pfnCalcPrivateVideoProcessorSize = vp_size;
   f->pfnCreateVideoProcessor = vp_create;
   f->pfnDestroyVideoProcessor = vp_destroy;
   f->pfnVideoProcessorSetOutputTargetRect = vp_target;
   f->pfnVideoProcessorSetOutputBackgroundColor = vp_back;
   f->pfnVideoProcessorSetOutputColorSpace = vp_out_space;
   f->pfnVideoProcessorSetStreamColorSpace = vp_in_space;
   f->pfnVideoProcessorSetStreamSourceRect = vp_from;
   f->pfnVideoProcessorSetStreamDestRect = vp_to;
   f->pfnVideoProcessorSetStreamRotation = vp_turn;
   f->pfnVideoProcessorBlt = vp_blt;
   f->pfnCalcPrivateVideoProcessorInputViewSize = vp_in_size;
   f->pfnCreateVideoProcessorInputView = vp_in;
   f->pfnCalcPrivateVideoProcessorOutputViewSize = vp_ov_size;
   f->pfnCreateVideoProcessorOutputView = vp_ov;
   *(void **)&f->pfnDestroyVideoProcessorEnum = *(void **)&f->pfnDestroyVideoProcessorInputView =
      *(void **)&f->pfnDestroyVideoProcessorOutputView = *(void **)&f->pfnVideoProcessorInputViewReadAfterWriteHazard =
      *(void **)&f->pfnGetVideoProcessorFilterRange = *(void **)&f->pfnGetVideoProcessorCustomRate =
      *(void **)&f->pfnVideoProcessorSetOutputAlphaFillMode = *(void **)&f->pfnVideoProcessorSetOutputConstriction =
      *(void **)&f->pfnVideoProcessorSetOutputStereoMode = *(void **)&f->pfnVideoProcessorSetStreamFrameFormat =
      *(void **)&f->pfnVideoProcessorSetStreamOutputRate = *(void **)&f->pfnVideoProcessorSetStreamAlpha =
      *(void **)&f->pfnVideoProcessorSetStreamPalette = *(void **)&f->pfnVideoProcessorSetStreamPixelAspectRatio =
      *(void **)&f->pfnVideoProcessorSetStreamLumaKey = *(void **)&f->pfnVideoProcessorSetStreamStereoFormat =
      *(void **)&f->pfnVideoProcessorSetStreamAutoProcessingMode = *(void **)&f->pfnVideoProcessorSetStreamFilter =
      (void *)mw_nothing;
}
