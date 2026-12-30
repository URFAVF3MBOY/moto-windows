/* SPDX-License-Identifier: MIT */
#include <initguid.h>

static D3D10_1DDI_DEVICEFUNCS mw_t10;
DEFINE_GUID(mw_h264_vld_nofgt, 0x1b81be68, 0xa0c7, 0x11d3, 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5);

static bool
mw_is_111(UINT Interface)
{
   return Interface == D3D11_1_DDI_INTERFACE_VERSION;
}

static SIZE_T APIENTRY mw_size(void) { return 64; }
static HRESULT APIENTRY mw_no(void) { return E_NOTIMPL; }
static void APIENTRY mw_nothing(void) { }

#include "mw_video.inc"

static void APIENTRY
mw11_update(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT sub, const D3D10_DDI_BOX *box, const void *p, UINT row,
            UINT depth, UINT flags)
{
   if (mw_is_nv12(r)) { mw_nv12_put(d, r, sub, box, p, row); return; }
   mw_t10.pfnResourceUpdateSubresourceUP(d, r, sub, box, p, row, depth);
}

static void APIENTRY
mw11_update_cb(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT sub, const D3D10_DDI_BOX *box, const void *p, UINT row,
               UINT depth, UINT flags)
{
   mw_t10.pfnDefaultConstantBufferUpdateSubresourceUP(d, r, sub, box, p, row, depth);
}

static void APIENTRY
mw11_copy_region(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, UINT dsub, UINT x, UINT y, UINT z, D3D10DDI_HRESOURCE src,
                 UINT ssub, const D3D10_DDI_BOX *box, UINT flags)
{
   if (mw_is_nv12(dst) && mw_is_nv12(src)) { mw_nv12_copy(d, dst, dsub, x, y, src, ssub, box); return; }
   mw_t10.pfnResourceCopyRegion(d, dst, dsub, x, y, z, src, ssub, box);
}

static void
mw11_cbs(enum pipe_shader_type stage, D3D10DDI_HDEVICE d, UINT start, UINT n, const D3D10DDI_HRESOURCE *b,
         const UINT *first, const UINT *num)
{
   struct pipe_context *pipe = CastPipeContext(d);
   for (UINT i = 0; i < n; i++) {
      struct pipe_constant_buffer cb;
      memset(&cb, 0, sizeof cb);
      cb.buffer = CastPipeResource(b[i]);
      if (cb.buffer) {
         const unsigned size = cb.buffer->width0;
         cb.buffer_offset = first ? MIN2(first[i] * 16, size) : 0;
         cb.buffer_size = num ? MIN2(num[i] * 16, size - cb.buffer_offset) : size - cb.buffer_offset;
      }
      pipe->set_constant_buffer(pipe, stage, start + i, false, &cb);
   }
}

#define MW11_CBS(name, stage, f10) \
static void APIENTRY name(D3D10DDI_HDEVICE d, UINT start, UINT n, const D3D10DDI_HRESOURCE *b, const UINT *first, \
                          const UINT *num) \
{ if (first || num) mw11_cbs(stage, d, start, n, b, first, num); else mw_t10.f10(d, start, n, b); }
MW11_CBS(mw11_vs_cbs, PIPE_SHADER_VERTEX, pfnVsSetConstantBuffers)
MW11_CBS(mw11_ps_cbs, PIPE_SHADER_FRAGMENT, pfnPsSetConstantBuffers)
MW11_CBS(mw11_gs_cbs, PIPE_SHADER_GEOMETRY, pfnGsSetConstantBuffers)

static void APIENTRY
mw11_targets(D3D10DDI_HDEVICE d, const D3D10DDI_HRENDERTARGETVIEW *v, UINT n, UINT clear, D3D10DDI_HDEPTHSTENCILVIEW z,
             const D3D11DDI_HUNORDEREDACCESSVIEW *u, const UINT *counts, UINT ustart, UINT nu, UINT rstart, UINT rsize)
{
   mw_t10.pfnSetRenderTargets(d, v, n, clear, z);
}

static BOOL APIENTRY
mw11_flush(D3D10DDI_HDEVICE d, UINT flags)
{
   mw_t10.pfnFlush(d);
   return TRUE;
}

static void APIENTRY mw11_relocate(D3D10DDI_HDEVICE d, D3D11_1DDI_DEVICEFUNCS *f) { }

static SIZE_T APIENTRY
mw11_res_size(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATERESOURCE *a)
{
   if (a->Format == DXGI_FORMAT_NV12 || a->DecoderBufferType != D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN)
      return MW_NV_AT + sizeof(struct mw_nv);
   return mw_t10.pfnCalcPrivateResourceSize(d, (const D3D10DDIARG_CREATERESOURCE *)a);
}

static void APIENTRY
mw11_res(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATERESOURCE *a, D3D10DDI_HRESOURCE h, D3D10DDI_HRTRESOURCE rt)
{
   if (a->DecoderBufferType != D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN) {
      struct mw_nv *n = mw_nv_of(h);
      memset(h.pDrvPrivate, 0, MW_NV_AT + sizeof(*n));
      CastResource(h)->Format = MW_DECODER_BUFFER;
      n->size = a->pMipInfoList[0].TexelWidth;
      n->mem = (uint8_t *)calloc(1, n->size);
      if (!n->mem)
         SetError(d, E_OUTOFMEMORY);
      return;
   }
   if (a->Format == DXGI_FORMAT_NV12) { mw_nv12_create(d, a, h, rt); return; }
   mw_t10.pfnCreateResource(d, (const D3D10DDIARG_CREATERESOURCE *)a, h, rt);
}

static SIZE_T APIENTRY
mw11_srv_size(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATESHADERRESOURCEVIEW *a)
{
   return mw_t10.pfnCalcPrivateShaderResourceViewSize(d, (const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *)a);
}

static void APIENTRY
mw11_srv(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATESHADERRESOURCEVIEW *a, D3D10DDI_HSHADERRESOURCEVIEW h,
         D3D10DDI_HRTSHADERRESOURCEVIEW rt)
{
   D3D10_1DDIARG_CREATESHADERRESOURCEVIEW b;
   memset(&b, 0, sizeof b);
   b.hDrvResource = mw_is_nv12(a->hDrvResource) && a->Format == DXGI_FORMAT_R8G8_UNORM ? mw_uv(a->hDrvResource) : a->hDrvResource;
   b.Format = a->Format;
   b.ResourceDimension = a->ResourceDimension;
   if (a->ResourceDimension == D3D11DDIRESOURCE_BUFFEREX) {
      b.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
      b.Buffer.FirstElement = a->BufferEx.FirstElement;
      b.Buffer.NumElements = a->BufferEx.NumElements;
   } else {
      STATIC_ASSERT(sizeof(b.Tex2D) >= sizeof(b.Tex1D) && sizeof(b.Tex2D) >= sizeof(b.Tex3D) &&
                    sizeof(b.Tex2D) >= sizeof(b.TexCube) && sizeof(b.Tex2D) >= sizeof(b.Buffer));
      memcpy(&b.Tex2D, &a->Tex2D, sizeof(b.Tex2D));
   }
   mw_t10.pfnCreateShaderResourceView(d, &b, h, rt);
}

static SIZE_T APIENTRY
mw11_dsv_size(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *a)
{
   return mw_t10.pfnCalcPrivateDepthStencilViewSize(d, NULL);
}

static void APIENTRY
mw11_dsv(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *a, D3D10DDI_HDEPTHSTENCILVIEW h,
         D3D10DDI_HRTDEPTHSTENCILVIEW rt)
{
   D3D10DDIARG_CREATEDEPTHSTENCILVIEW b;
   memset(&b, 0, sizeof b);
   b.hDrvResource = a->hDrvResource;
   b.Format = a->Format;
   b.ResourceDimension = a->ResourceDimension;
   STATIC_ASSERT(sizeof(b.Tex2D) >= sizeof(b.Tex1D) && sizeof(b.Tex2D) >= sizeof(b.TexCube));
   memcpy(&b.Tex2D, &a->Tex2D, sizeof(b.Tex2D));
   mw_t10.pfnCreateDepthStencilView(d, &b, h, rt);
}

static SIZE_T APIENTRY mw11_blend_size(D3D10DDI_HDEVICE d, const D3D11_1_DDI_BLEND_DESC *a) { return sizeof(BlendState); }

static void APIENTRY
mw11_blend(D3D10DDI_HDEVICE d, const D3D11_1_DDI_BLEND_DESC *a, D3D10DDI_HBLENDSTATE h, D3D10DDI_HRTBLENDSTATE rt)
{
   D3D10_1_DDI_BLEND_DESC b;
   memset(&b, 0, sizeof b);
   b.AlphaToCoverageEnable = a->AlphaToCoverageEnable;
   b.IndependentBlendEnable = a->IndependentBlendEnable;
   for (unsigned i = 0; i < D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      b.RenderTarget[i].BlendEnable = a->RenderTarget[i].BlendEnable;
      b.RenderTarget[i].SrcBlend = a->RenderTarget[i].SrcBlend;
      b.RenderTarget[i].DestBlend = a->RenderTarget[i].DestBlend;
      b.RenderTarget[i].BlendOp = a->RenderTarget[i].BlendOp;
      b.RenderTarget[i].SrcBlendAlpha = a->RenderTarget[i].SrcBlendAlpha;
      b.RenderTarget[i].DestBlendAlpha = a->RenderTarget[i].DestBlendAlpha;
      b.RenderTarget[i].BlendOpAlpha = a->RenderTarget[i].BlendOpAlpha;
      b.RenderTarget[i].RenderTargetWriteMask = a->RenderTarget[i].RenderTargetWriteMask;
   }
   mw_t10.pfnCreateBlendState(d, &b, h, rt);
}

static SIZE_T APIENTRY mw11_rast_size(D3D10DDI_HDEVICE d, const D3D11_1_DDI_RASTERIZER_DESC *a) { return sizeof(RasterizerState); }

static void APIENTRY
mw11_rast(D3D10DDI_HDEVICE d, const D3D11_1_DDI_RASTERIZER_DESC *a, D3D10DDI_HRASTERIZERSTATE h,
          D3D10DDI_HRTRASTERIZERSTATE rt)
{
   mw_t10.pfnCreateRasterizerState(d, (const D3D10_DDI_RASTERIZER_DESC *)a, h, rt);
}

static SIZE_T APIENTRY
mw11_sh_size(D3D10DDI_HDEVICE d, const UINT *code, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s)
{
   return mw_t10.pfnCalcPrivateShaderSize(d, code, NULL);
}

#define MW11_SHADER(name, f10) \
static void APIENTRY name(D3D10DDI_HDEVICE d, const UINT *code, D3D10DDI_HSHADER h, D3D10DDI_HRTSHADER rt, \
                          const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) { mw_t10.f10(d, code, h, rt, NULL); }
MW11_SHADER(mw11_vs, pfnCreateVertexShader)
MW11_SHADER(mw11_gs, pfnCreateGeometryShader)
MW11_SHADER(mw11_ps, pfnCreatePixelShader)

static SIZE_T APIENTRY
mw11_so_size(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *a,
             const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s)
{
   return mw_t10.pfnCalcPrivateGeometryShaderWithStreamOutput(d, NULL, NULL);
}

static void APIENTRY
mw11_so(D3D10DDI_HDEVICE d, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *a, D3D10DDI_HSHADER h,
        D3D10DDI_HRTSHADER rt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s)
{
   D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY e[256];
   D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT b;
   memset(e, 0, sizeof e);
   memset(&b, 0, sizeof b);
   b.pShaderCode = a->pShaderCode;
   b.pOutputStreamDecl = e;
   b.NumEntries = MIN2(a->NumEntries, ARRAY_SIZE(e));
   for (unsigned i = 0; i < b.NumEntries; i++) {
      e[i].OutputSlot = a->pOutputStreamDecl[i].OutputSlot;
      e[i].RegisterIndex = a->pOutputStreamDecl[i].RegisterIndex;
      e[i].RegisterMask = a->pOutputStreamDecl[i].RegisterMask;
   }
   b.StreamOutputStrideInBytes = a->NumStrides ? a->BufferStridesInBytes[0] : 0;
   mw_t10.pfnCreateGeometryShaderWithStreamOutput(d, &b, h, rt, NULL);
}

static void APIENTRY mw11_no_contexts(D3D10DDI_HDEVICE d, UINT *n, D3D11DDI_HANDLESIZE *s) { *n = 0; }

#define MW11_IFACES(name, f10) \
static void APIENTRY name(D3D10DDI_HDEVICE d, D3D10DDI_HSHADER h, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) \
{ mw_t10.f10(d, h); }
MW11_IFACES(mw11_vs_if, pfnVsSetShader)
MW11_IFACES(mw11_ps_if, pfnPsSetShader)
MW11_IFACES(mw11_gs_if, pfnGsSetShader)

static void APIENTRY
mw11_direct_flip(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE a, D3D10DDI_HRESOURCE b, UINT flags, BOOL *yes)
{
   *yes = FALSE;
}

static void APIENTRY
mw11_clear_view(D3D10DDI_HDEVICE d, D3D11DDI_HANDLETYPE type, void *view, const FLOAT color[4],
                const D3D10_DDI_RECT *rects, UINT n)
{
   if (type != D3D10DDI_HT_RENDERTARGETVIEW || !view)
      return;
   D3D10DDI_HRENDERTARGETVIEW h;
   h.pDrvPrivate = view;
   if (!n) {
      FLOAT c[4] = { color[0], color[1], color[2], color[3] };
      mw_t10.pfnClearRenderTargetView(d, h, c);
      return;
   }
   struct pipe_context *pipe = CastPipeContext(d);
   struct pipe_surface *s = CastPipeRenderTargetView(h);
   if (!s)
      return;
   union pipe_color_union c;
   for (unsigned i = 0; i < 4; i++) {
      if (util_format_is_pure_sint(s->format))
         c.i[i] = (int)color[i];
      else if (util_format_is_pure_uint(s->format))
         c.ui[i] = (unsigned)color[i];
      else
         c.f[i] = color[i];
   }
   for (UINT i = 0; i < n; i++) {
      const int x0 = MAX2(rects[i].left, 0), y0 = MAX2(rects[i].top, 0);
      const int x1 = MIN2(rects[i].right, (int)s->width), y1 = MIN2(rects[i].bottom, (int)s->height);
      if (x1 > x0 && y1 > y0)
         pipe->clear_render_target(pipe, s, &c, x0, y0, x1 - x0, y1 - y0, false);
   }
}

static void APIENTRY mwv_profiles(D3D10DDI_HDEVICE d, UINT *n) { *n = 1; }
static void APIENTRY mwv_profile(D3D10DDI_HDEVICE d, UINT i, GUID *g) { *g = mw_h264_vld_nofgt; }

static bool
mwv_ok(const D3D11_1DDI_VIDEO_DECODER_DESC *v)
{
   return IsEqualGUID(v->Guid, mw_h264_vld_nofgt) && v->OutputFormat == DXGI_FORMAT_NV12 && v->SampleWidth >= 64 &&
          v->SampleHeight >= 64 && v->SampleWidth <= 1920 && v->SampleHeight <= 1088;
}

static void APIENTRY
mwv_format(D3D10DDI_HDEVICE d, const GUID *g, DXGI_FORMAT f, BOOL *yes)
{
   *yes = IsEqualGUID(*g, mw_h264_vld_nofgt) && f == DXGI_FORMAT_NV12;
}

static void APIENTRY
mwv_configs(D3D10DDI_HDEVICE d, const D3D11_1DDI_VIDEO_DECODER_DESC *v, UINT *n)
{
   *n = mwv_ok(v) ? 1 : 0;
}

static void APIENTRY
mwv_config(D3D10DDI_HDEVICE d, const D3D11_1DDI_VIDEO_DECODER_DESC *v, UINT i, D3D11_1DDI_VIDEO_DECODER_CONFIG *c)
{
   static const GUID none = { 0x1b81bed0, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };
   memset(c, 0, sizeof *c);
   c->guidConfigBitstreamEncryption = c->guidConfigMBcontrolEncryption = c->guidConfigResidDiffEncryption = none;
   c->ConfigBitstreamRaw = 2;
   c->ConfigMinRenderTargetBuffCount = 4;
}

static const struct { D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE type; UINT size; } mwv_buf[] = {
   { D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, 4096 },
   { D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, 4096 },
   { D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL, 65536 },
   { D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM, 0x200000 },
};

static void APIENTRY
mwv_buffers(D3D10DDI_HDEVICE d, const D3D11_1DDI_VIDEO_DECODER_DESC *v, UINT *n)
{
   *n = mwv_ok(v) ? ARRAY_SIZE(mwv_buf) : 0;
}

static void APIENTRY
mwv_buffer(D3D10DDI_HDEVICE d, const D3D11_1DDI_VIDEO_DECODER_DESC *v, UINT i, D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *b)
{
   memset(b, 0, sizeof *b);
   if (i >= ARRAY_SIZE(mwv_buf))
      return;
   b->Type = mwv_buf[i].type;
   b->Size = mwv_buf[i].size;
   b->Usage = D3D10_DDI_USAGE_DYNAMIC;
}

static void APIENTRY mwv_no_vp_format(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSORENUM h, DXGI_FORMAT f, UINT *caps) { *caps = 0; }
static void APIENTRY mwv_no_vp_caps(D3D10DDI_HDEVICE d, D3D11_1DDI_HVIDEOPROCESSORENUM h, D3D11_1DDI_VIDEO_PROCESSOR_CAPS *c) { memset(c, 0, sizeof *c); }

static HRESULT APIENTRY mwv_vp_enum(void) { return S_OK; }

static HRESULT APIENTRY
mw11_sub_object(D3D10DDI_HDEVICE d, UINT32 id, SIZE_T insize, void *in, SIZE_T outsize, void *out)
{
   struct video_input { BOOL Relocate; D3D11_1DDI_VIDEODEVICEFUNCS *Funcs; } *v = (struct video_input *)in;
   mw_log("sub object %u: in %u, out %u", id, (unsigned)insize, (unsigned)outsize);
   if (id != 2 || !v || insize < sizeof(*v) || !v->Funcs)
      return E_NOTIMPL;
   D3D11_1DDI_VIDEODEVICEFUNCS *f = v->Funcs;
   for (unsigned i = 0; i < sizeof(*f) / sizeof(void *); i++)
      ((void **)f)[i] = (void *)mw_no;
   *(void **)&f->pfnCalcPrivateVideoProcessorEnumSize =
      *(void **)&f->pfnCalcPrivateVideoProcessorSize = *(void **)&f->pfnCalcPrivateVideoDecoderOutputViewSize =
      *(void **)&f->pfnCalcPrivateVideoProcessorInputViewSize = *(void **)&f->pfnCalcPrivateVideoProcessorOutputViewSize =
      *(void **)&f->pfnCalcPrivateCryptoSessionSize = *(void **)&f->pfnCalcPrivateAuthenticatedChannelSize = (void *)mw_size;
   f->pfnCalcPrivateVideoDecoderSize = mwv_dec_size;
   f->pfnCreateVideoDecoder = mwv_create;
   f->pfnDestroyVideoDecoder = mwv_destroy;
   f->pfnCreateVideoDecoderOutputView = mwv_view_create;
   f->pfnVideoDecoderBeginFrame = mwv_begin;
   f->pfnVideoDecoderSubmitBuffers = mwv_submit;
   f->pfnVideoDecoderEndFrame = mwv_end;
   *(void **)&f->pfnDestroyVideoDecoderOutputView = *(void **)&f->pfnDestroyVideoProcessorEnum =
      *(void **)&f->pfnVideoDecoderGetHandle = (void *)mw_nothing;
   *(void **)&f->pfnCreateVideoProcessorEnum = (void *)mwv_vp_enum;
   f->pfnGetVideoDecoderProfileCount = mwv_profiles;
   f->pfnGetVideoDecoderProfile = mwv_profile;
   f->pfnCheckVideoDecoderFormat = mwv_format;
   f->pfnGetVideoDecoderConfigCount = mwv_configs;
   f->pfnGetVideoDecoderConfig = mwv_config;
   f->pfnGetVideoDecoderBufferTypeCount = mwv_buffers;
   f->pfnGetVideoDecoderBufferInfo = mwv_buffer;
   f->pfnCheckVideoProcessorFormat = mwv_no_vp_format;
   f->pfnGetVideoProcessorCaps = mwv_no_vp_caps;
   return S_OK;
}

static HRESULT APIENTRY
mw11_blt1(DXGI_DDI_ARG_BLT1 *b)
{
   struct pipe_context *pipe = CastPipeDevice(b->hDevice);
   struct pipe_resource *dst = CastPipeResource(b->hDstResource), *src = CastPipeResource(b->hSrcResource);
   if (!dst || !src)
      return E_INVALIDARG;
   struct pipe_blit_info i;
   memset(&i, 0, sizeof i);
   i.dst.resource = dst;
   i.dst.format = dst->format;
   i.dst.box.z = b->DstSubresource / (dst->last_level + 1);
   i.dst.level = b->DstSubresource % (dst->last_level + 1);
   i.dst.box.x = b->DstLeft;
   i.dst.box.y = b->DstTop;
   i.dst.box.width = b->DstRight - b->DstLeft;
   i.dst.box.height = b->DstBottom - b->DstTop;
   i.dst.box.depth = 1;
   i.src.resource = src;
   i.src.format = src->format;
   i.src.box.z = b->SrcSubresource / (src->last_level + 1);
   i.src.level = b->SrcSubresource % (src->last_level + 1);
   i.src.box.x = b->SrcLeft;
   i.src.box.y = b->SrcTop;
   i.src.box.width = b->SrcRight - b->SrcLeft;
   i.src.box.height = b->SrcBottom - b->SrcTop;
   i.src.box.depth = 1;
   i.mask = PIPE_MASK_RGBA;
   i.filter = i.src.box.width == i.dst.box.width && i.src.box.height == i.dst.box.height ? PIPE_TEX_FILTER_NEAREST
                                                                                        : PIPE_TEX_FILTER_LINEAR;
   pipe->blit(pipe, &i);
   return S_OK;
}

static HRESULT APIENTRY mw11_kept(void *a) { return S_OK; }

static HRESULT APIENTRY
mw11_reclaim(DXGI_DDI_ARG_RECLAIMRESOURCES *a)
{
   if (a->pDiscarded)
      memset(a->pDiscarded, 0, a->Resources * sizeof *a->pDiscarded);
   return S_OK;
}

#include "mw_d3d11.inc"

static void
mw11_fill(D3D10DDIARG_CREATEDEVICE *c, const D3D10_1DDI_DEVICEFUNCS *t10)
{
   mw_t10 = *t10;
   D3D11_1DDI_DEVICEFUNCS *f = c->p11_1DeviceFuncs;
   for (unsigned i = 0; i < sizeof(*f) / sizeof(void *); i++)
      ((void **)f)[i] = (void *)mw_nothing;
#define S(x) f->x = mw_t10.x
   S(pfnPsSetShaderResources); S(pfnPsSetShader); S(pfnPsSetSamplers); S(pfnVsSetShader); S(pfnDrawIndexed); S(pfnDraw);
   S(pfnDynamicIABufferMapNoOverwrite); S(pfnDynamicIABufferUnmap); S(pfnDynamicConstantBufferMapDiscard);
   S(pfnDynamicIABufferMapDiscard); S(pfnDynamicConstantBufferUnmap); S(pfnIaSetInputLayout); S(pfnIaSetVertexBuffers);
   S(pfnIaSetIndexBuffer); S(pfnDrawIndexedInstanced); S(pfnDrawInstanced); S(pfnDynamicResourceMapDiscard);
   S(pfnDynamicResourceUnmap); S(pfnGsSetShader); S(pfnIaSetTopology); S(pfnStagingResourceMap); S(pfnStagingResourceUnmap);
   S(pfnVsSetShaderResources); S(pfnVsSetSamplers); S(pfnGsSetShaderResources); S(pfnGsSetSamplers);
   S(pfnShaderResourceViewReadAfterWriteHazard); S(pfnResourceReadAfterWriteHazard); S(pfnSetBlendState);
   S(pfnSetDepthStencilState); S(pfnSetRasterizerState); S(pfnQueryEnd); S(pfnQueryBegin); S(pfnSoSetTargets);
   S(pfnDrawAuto); S(pfnSetViewports); S(pfnSetScissorRects); S(pfnClearRenderTargetView); S(pfnClearDepthStencilView);
   S(pfnSetPredication); S(pfnQueryGetData); S(pfnGenMips); S(pfnResourceCopy); S(pfnResourceResolveSubresource);
   S(pfnResourceMap); S(pfnResourceUnmap); S(pfnResourceIsStagingBusy); S(pfnCalcPrivateOpenedResourceSize);
   S(pfnOpenResource); S(pfnDestroyResource); S(pfnDestroyShaderResourceView); S(pfnCalcPrivateRenderTargetViewSize);
   S(pfnCreateRenderTargetView); S(pfnDestroyRenderTargetView); S(pfnDestroyDepthStencilView);
   S(pfnCalcPrivateElementLayoutSize); S(pfnCreateElementLayout); S(pfnDestroyElementLayout); S(pfnDestroyBlendState);
   S(pfnCalcPrivateDepthStencilStateSize); S(pfnCreateDepthStencilState); S(pfnDestroyDepthStencilState);
   S(pfnDestroyRasterizerState); S(pfnDestroyShader); S(pfnCalcPrivateSamplerSize); S(pfnCreateSampler);
   S(pfnDestroySampler); S(pfnCalcPrivateQuerySize); S(pfnCreateQuery); S(pfnDestroyQuery); S(pfnCheckFormatSupport);
   S(pfnCheckMultisampleQualityLevels); S(pfnCheckCounterInfo); S(pfnCheckCounter); S(pfnDestroyDevice);
   S(pfnSetTextFilterSize); S(pfnResourceConvert);
#undef S
   f->pfnDynamicConstantBufferMapNoOverwrite = mw_t10.pfnDynamicIABufferMapNoOverwrite;
   f->pfnDefaultConstantBufferUpdateSubresourceUP = mw11_update_cb;
   f->pfnResourceUpdateSubresourceUP = mw11_update;
   f->pfnResourceCopyRegion = mw11_copy_region;
   f->pfnResourceConvertRegion = mw11_copy_region;
   f->pfnVsSetConstantBuffers = mw11_vs_cbs;
   f->pfnPsSetConstantBuffers = mw11_ps_cbs;
   f->pfnGsSetConstantBuffers = mw11_gs_cbs;
   f->pfnSetRenderTargets = mw11_targets;
   f->pfnFlush = mw11_flush;
   f->pfnResourceMap = mw11_map;
   f->pfnResourceUnmap = mw11_unmap;
   f->pfnDynamicResourceMapDiscard = mw11_map_dyn;
   f->pfnDynamicResourceUnmap = mw11_unmap_dyn;
   f->pfnStagingResourceMap = mw11_map_st;
   f->pfnStagingResourceUnmap = mw11_unmap_st;
   f->pfnDynamicIABufferMapDiscard = mw11_map_ia;
   f->pfnDynamicIABufferMapNoOverwrite = mw11_map_iano;
   f->pfnDynamicIABufferUnmap = mw11_unmap_ia;
   f->pfnDestroyResource = mw11_destroy;
   f->pfnResourceCopy = f->pfnResourceConvert = mw11_copy;
   f->pfnCreateRenderTargetView = mw11_rtv;
   f->pfnCheckFormatSupport = mw11_format;
   f->pfnRelocateDeviceFuncs = mw11_relocate;
   f->pfnCalcPrivateResourceSize = mw11_res_size;
   f->pfnCreateResource = mw11_res;
   f->pfnCalcPrivateShaderResourceViewSize = mw11_srv_size;
   f->pfnCreateShaderResourceView = mw11_srv;
   f->pfnCalcPrivateDepthStencilViewSize = mw11_dsv_size;
   f->pfnCreateDepthStencilView = mw11_dsv;
   f->pfnCalcPrivateBlendStateSize = mw11_blend_size;
   f->pfnCreateBlendState = mw11_blend;
   f->pfnCalcPrivateRasterizerStateSize = mw11_rast_size;
   f->pfnCreateRasterizerState = mw11_rast;
   f->pfnCalcPrivateShaderSize = mw11_sh_size;
   f->pfnCreateVertexShader = mw11_vs;
   f->pfnCreateGeometryShader = mw11_gs;
   f->pfnCreatePixelShader = mw11_ps;
   f->pfnCalcPrivateGeometryShaderWithStreamOutput = mw11_so_size;
   f->pfnCreateGeometryShaderWithStreamOutput = mw11_so;
   f->pfnVsSetShaderWithIfaces = mw11_vs_if;
   f->pfnPsSetShaderWithIfaces = mw11_ps_if;
   f->pfnGsSetShaderWithIfaces = mw11_gs_if;
   f->pfnCheckDeferredContextHandleSizes = mw11_no_contexts;
   f->pfnCheckDirectFlipSupport = mw11_direct_flip;
   f->pfnClearView = mw11_clear_view;
   *(void **)&f->pfnCalcDeferredContextHandleSize = *(void **)&f->pfnCalcPrivateDeferredContextSize =
      *(void **)&f->pfnCalcPrivateCommandListSize = *(void **)&f->pfnCalcPrivateTessellationShaderSize =
      *(void **)&f->pfnCalcPrivateUnorderedAccessViewSize = (void *)mw_size;
   if (mw_caps11())
      l5_fill(f);
   if (c->ppfnRetrieveSubObject)
      *c->ppfnRetrieveSubObject = mw11_sub_object;

   DXGI1_2_DDI_BASE_FUNCTIONS *x = c->DXGIBaseDDI.pDXGIDDIBaseFunctions3;
   *(void **)&x->pfnResolveSharedResource = *(void **)&x->pfnOfferResources = (void *)mw11_kept;
   x->pfnBlt1 = mw11_blt1;
   x->pfnReclaimResources = mw11_reclaim;
   *(void **)&x->pfnGetMultiplaneOverlayCaps = *(void **)&x->pfnGetMultiplaneOverlayFilterRange =
      *(void **)&x->pfnCheckMultiplaneOverlaySupport = *(void **)&x->pfnPresentMultiplaneOverlay = (void *)mw_no;
}
