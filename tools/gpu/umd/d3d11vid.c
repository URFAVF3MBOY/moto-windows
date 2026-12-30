/* SPDX-License-Identifier: MIT */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11_1.h>
#include <dxva.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

static const unsigned char *P; static unsigned Pn;
static unsigned u(unsigned n) { unsigned v = 0; while (n--) { v = v << 1 | (P[Pn >> 3] >> (7 - (Pn & 7)) & 1); Pn++; } return v; }
static unsigned ue(void) { unsigned z = 0; while (z < 31 && !u(1)) z++; return (1u << z) - 1 + u(z); }
static int se(void) { unsigned v = ue(); return v & 1 ? (int)(v + 1) / 2 : -(int)(v / 2); }

static struct { int l2f, poct, l2p, dz, refs, w1, h1, one, mbaff, d8; int ref_idc, nal; } S;
static DXVA_PicParams_H264 G;
static unsigned char Rb[4096];

static void raw(const unsigned char *n, unsigned len)
{
    unsigned i, k = 0, z = 0;
    memset(Rb, 0, sizeof Rb);
    for (i = 0; i < len && k < sizeof(Rb) - 8; i++) {
        if (z >= 2 && n[i] == 3) { z = 0; continue; }
        z = n[i] ? 0 : z + 1; Rb[k++] = n[i];
    }
    P = Rb; Pn = 0;
}

static void sps(void)
{
    const unsigned prof = u(8); u(16); ue();
    if (prof == 100) { ue(); ue(); ue(); u(1); if (u(1)) printf("scaling lists in the clip: not handled\n"); }
    S.l2f = ue(); S.poct = ue(); if (!S.poct) S.l2p = ue();
    S.refs = ue(); u(1); S.w1 = ue(); S.h1 = ue(); S.one = u(1); if (!S.one) S.mbaff = u(1); S.d8 = u(1);
}

static void pps(void)
{
    memset(&G, 0, sizeof G);
    ue(); ue();
    G.entropy_coding_mode_flag = u(1); G.pic_order_present_flag = u(1); G.num_slice_groups_minus1 = ue();
    G.num_ref_idx_l0_active_minus1 = ue(); G.num_ref_idx_l1_active_minus1 = ue();
    G.weighted_pred_flag = u(1); G.weighted_bipred_idc = u(2);
    G.pic_init_qp_minus26 = se(); G.pic_init_qs_minus26 = se(); G.chroma_qp_index_offset = se();
    G.deblocking_filter_control_present_flag = u(1); G.constrained_intra_pred_flag = u(1); G.redundant_pic_cnt_present_flag = u(1);
    G.second_chroma_qp_index_offset = G.chroma_qp_index_offset;
    unsigned end = sizeof(Rb) * 8 - 1; while (end && !(P[end >> 3] >> (7 - (end & 7)) & 1)) end--;
    if (Pn < end) { G.transform_8x8_mode_flag = u(1); u(1); G.second_chroma_qp_index_offset = se(); }
    G.wFrameWidthInMbsMinus1 = S.w1; G.wFrameHeightInMbsMinus1 = S.h1; G.num_ref_frames = S.refs;
    G.chroma_format_idc = 1; G.frame_mbs_only_flag = S.one; G.MbaffFrameFlag = S.mbaff; G.MbsConsecutiveFlag = 1;
    G.log2_max_frame_num_minus4 = S.l2f; G.pic_order_cnt_type = S.poct; G.log2_max_pic_order_cnt_lsb_minus4 = S.l2p;
    G.direct_8x8_inference_flag = S.d8; G.ContinuationFlag = 1; G.Reserved16Bits = 3;
}

static int play9(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11VideoDevice *v, ID3D11VideoDecoder *dec, const GUID *g, int c, char **a)
{
    static unsigned char b[0x200000];
    enum { SLICES = 12 };
    const unsigned w = atoi(a[2]), h = atoi(a[3]);
    int map[8]; unsigned n, frames = 0, shown = 0, i, k; double ms = 0;
    ID3D11VideoContext *vc = NULL; ID3D11Texture2D *t = NULL, *st = NULL; ID3D11VideoDecoderOutputView *view[SLICES] = { 0 };
    D3D11_TEXTURE2D_DESC d = { w, h, 1, SLICES, DXGI_FORMAT_NV12, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE };
    ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11VideoContext, (void **)&vc);
    HRESULT hr = ID3D11Device_CreateTexture2D(dev, &d, NULL, &t);
    d.ArraySize = 1; d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(hr) || FAILED(hr = ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) { printf("textures %08lx\n", hr); return 1; }
    for (i = 0; i < SLICES; i++) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC o = { *g, D3D11_VDOV_DIMENSION_TEXTURE2D }; o.Texture2D.ArraySlice = i;
        if (FAILED(hr = ID3D11VideoDevice_CreateVideoDecoderOutputView(v, (ID3D11Resource *)t, &o, &view[i]))) { printf("view %08lx\n", hr); return 1; }
    }
    for (i = 0; i < 8; i++) map[i] = -1;
    FILE *f = fopen(a[1], "rb"), *o = c > 4 ? fopen(a[4], "wb") : NULL; if (!f) return 1;
    LARGE_INTEGER q, t0, t1; QueryPerformanceFrequency(&q);
    while (fread(b, 1, 4, f) == 4) {
        n = b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
        if (n > sizeof b || fread(b, 1, n, f) != n || !n) break;
        unsigned sizes[8] = { n }, parts = 1, at = 0, m = b[n - 1];
        if ((m & 0xe0) == 0xc0) {
            const unsigned by = (m >> 3 & 3) + 1, cnt = (m & 7) + 1, idx = 2 + by * cnt;
            if (n >= idx && b[n - idx] == m)
                for (parts = cnt, i = 0; i < cnt; i++) for (sizes[i] = 0, k = 0; k < by; k++) sizes[i] |= b[n - idx + 1 + i * by + k] << 8 * k;
        }
        for (unsigned p = 0; p < parts; at += sizes[p++]) {
            int slice, show, key, refresh, res, intra = 0;
            if (!sizes[p] || at + sizes[p] > n) continue;
            P = b + at; Pn = 0;
            u(2); k = u(1); k |= u(1) << 1; if (k == 3) u(1);
            if (u(1)) { slice = map[u(3)]; show = 1; }
            else {
                key = !u(1); show = u(1); res = u(1); refresh = 0xff;
                if (key) { u(24); }
                else { if (!show) intra = u(1); if (!res) u(2); if (intra) u(24); refresh = u(8); }
                for (slice = 0; slice < SLICES; slice++) { for (i = 0; i < 8 && map[i] != slice; i++) ; if (i == 8) break; }
                DXVA_PicParams_VP9 pp; memset(&pp, 0, sizeof pp);
                pp.CurrPic.bPicEntry = (UCHAR)slice; pp.width = w; pp.height = h; pp.frame_type = !key; pp.show_frame = show; pp.intra_only = intra;
                pp.error_resilient_mode = res; pp.subsampling_x = pp.subsampling_y = 1; pp.StatusReportFeedbackNumber = ++frames;
                DXVA_Slice_VPx_Short sl = { 0, sizes[p], 0 };
                QueryPerformanceCounter(&t0);
                if (FAILED(hr = ID3D11VideoContext_DecoderBeginFrame(vc, dec, view[slice], 0, NULL))) { printf("begin %08lx\n", hr); return 1; }
                const struct { D3D11_VIDEO_DECODER_BUFFER_TYPE t; const void *p; unsigned n; } bufs[3] = { { D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &pp, sizeof pp },
                    { D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, &sl, sizeof sl }, { D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, b + at, sizes[p] } };
                D3D11_VIDEO_DECODER_BUFFER_DESC bd[3] = { 0 };
                for (i = 0; i < 3; i++) {
                    UINT size = 0; void *to = NULL;
                    hr = ID3D11VideoContext_GetDecoderBuffer(vc, dec, bufs[i].t, &size, &to);
                    if (FAILED(hr) || size < bufs[i].n) { printf("buffer %u: %08lx size %u\n", i, hr, size); return 1; }
                    memcpy(to, bufs[i].p, bufs[i].n);
                    ID3D11VideoContext_ReleaseDecoderBuffer(vc, dec, bufs[i].t);
                    bd[i].BufferType = bufs[i].t; bd[i].DataSize = bufs[i].n;
                }
                hr = ID3D11VideoContext_SubmitDecoderBuffers(vc, dec, 3, bd);
                HRESULT h2 = ID3D11VideoContext_DecoderEndFrame(vc, dec);
                QueryPerformanceCounter(&t1); ms += (t1.QuadPart - t0.QuadPart) * 1e3 / q.QuadPart;
                if (FAILED(hr) || FAILED(h2)) { printf("frame %u: submit %08lx end %08lx\n", frames, hr, h2); return 1; }
                for (i = 0; i < 8; i++) if (refresh >> i & 1) map[i] = slice;
            }
            if (!show || slice < 0) continue;
            shown++;
            if (o) {
                D3D11_MAPPED_SUBRESOURCE mp;
                ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)st, 0, 0, 0, 0, (ID3D11Resource *)t, slice, NULL);
                if (FAILED(hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &mp))) { printf("map %08lx\n", hr); return 1; }
                for (i = 0; i < h + h / 2; i++) fwrite((char *)mp.pData + i * mp.RowPitch, 1, w, o);
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
            }
        }
    }
    if (o) fclose(o);
    printf("VP9: %u frames, %u shown, %.2f ms each; device %08lx\n", frames, shown, frames ? ms / frames : 0, ID3D11Device_GetDeviceRemovedReason(dev));
    return 0;
}

static int play(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11VideoDevice *v, ID3D11VideoDecoder *dec, const GUID *g, int c, char **a)
{
    static unsigned char b[0x200000];
    enum { SLICES = 8 };
    const unsigned w = atoi(a[2]), h = atoi(a[3]), keep = c > 5 ? atoi(a[5]) : 60;
    ID3D11VideoContext *vc = NULL; ID3D11Texture2D *t = NULL, *st = NULL; ID3D11VideoDecoderOutputView *view[SLICES] = { 0 };
    ID3D11ShaderResourceView *sy = NULL, *suv = NULL;
    HRESULT hr = ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11VideoContext, (void **)&vc);
    D3D11_TEXTURE2D_DESC d = { w, h, 1, SLICES, DXGI_FORMAT_NV12, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE };
    printf("video context %08lx\n", hr);
    printf("textures %08lx\n", hr = ID3D11Device_CreateTexture2D(dev, &d, NULL, &t)); if (FAILED(hr)) return 1;
    d.ArraySize = 1; d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    printf("staging %08lx\n", hr = ID3D11Device_CreateTexture2D(dev, &d, NULL, &st)); if (FAILED(hr)) return 1;
    for (UINT i = 0; i < SLICES; i++) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC o = { *g, D3D11_VDOV_DIMENSION_TEXTURE2D }; o.Texture2D.ArraySlice = i;
        hr = ID3D11VideoDevice_CreateVideoDecoderOutputView(v, (ID3D11Resource *)t, &o, &view[i]);
        if (FAILED(hr)) { printf("view %08lx\n", hr); return 1; }
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = { DXGI_FORMAT_R8_UNORM, D3D11_SRV_DIMENSION_TEXTURE2DARRAY }; sd.Texture2DArray.MipLevels = 1; sd.Texture2DArray.ArraySize = 1; sd.Texture2DArray.FirstArraySlice = 2;
    hr = ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)t, &sd, &sy); printf("luma view %08lx", hr);
    sd.Format = DXGI_FORMAT_R8G8_UNORM; hr = ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)t, &sd, &suv); printf(" chroma view %08lx\n", hr);
    FILE *f = fopen(a[1], "rb"), *o = c > 4 ? fopen(a[4], "wb") : NULL; if (!f) return 1;
    unsigned n, pic = 0; double ms = 0; LARGE_INTEGER q, t0, t1; QueryPerformanceFrequency(&q);
    while (fread(b, 1, 4, f) == 4) {
        n = b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
        if (n > sizeof b || fread(b, 1, n, f) != n) break;
        DXVA_Slice_H264_Short sl[64]; unsigned ns = 0, i, at = 0, have = 0;
        for (i = 0; i + 3 <= n + 3; i++) {
            const int start = i + 3 < n && !b[i] && !b[i + 1] && b[i + 2] == 1;
            if (!start && i < n) continue;
            if (have) {
                const unsigned char *nal = b + at + 3; const int type = nal[0] & 31;
                raw(nal + 1, (i < n ? i : n) - at - 4);
                if (type == 7) sps();
                else if (type == 8) pps();
                else if ((type == 1 || type == 5) && ns < 64) {
                    sl[ns].BSNALunitDataLocation = at; sl[ns].SliceBytesInBuffer = (i < n ? i : n) - at; sl[ns++].wBadSliceChopping = 0;
                    G.RefPicFlag = (nal[0] >> 5 & 3) != 0;
                    ue(); ue(); ue(); G.frame_num = u(S.l2f + 4);
                }
            }
            if (!start) break;
            at = i; have = 1; i += 2;
        }
        if (!ns) continue;
        G.StatusReportFeedbackNumber = pic + 1; memset(G.RefFrameList, 0xFF, sizeof G.RefFrameList); G.CurrPic.bPicEntry = pic % SLICES;
        DXVA_Qmatrix_H264 qm; memset(&qm, 16, sizeof qm);
        QueryPerformanceCounter(&t0);
        hr = ID3D11VideoContext_DecoderBeginFrame(vc, dec, view[pic % SLICES], 0, NULL);
        if (FAILED(hr)) { printf("begin %08lx\n", hr); return 1; }
        const struct { D3D11_VIDEO_DECODER_BUFFER_TYPE t; const void *p; unsigned n; } bufs[4] = {
            { D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &G, sizeof G }, { D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &qm, sizeof qm },
            { D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, sl, ns * sizeof sl[0] }, { D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, b, n } };
        D3D11_VIDEO_DECODER_BUFFER_DESC bd[4] = { 0 };
        for (i = 0; i < 4; i++) {
            UINT size = 0; void *p = NULL;
            hr = ID3D11VideoContext_GetDecoderBuffer(vc, dec, bufs[i].t, &size, &p);
            if (FAILED(hr) || size < bufs[i].n) { printf("buffer %u: %08lx size %u\n", i, hr, size); return 1; }
            memcpy(p, bufs[i].p, bufs[i].n);
            ID3D11VideoContext_ReleaseDecoderBuffer(vc, dec, bufs[i].t);
            bd[i].BufferType = bufs[i].t; bd[i].DataSize = bufs[i].n;
        }
        hr = ID3D11VideoContext_SubmitDecoderBuffers(vc, dec, 4, bd);
        HRESULT h2 = ID3D11VideoContext_DecoderEndFrame(vc, dec);
        QueryPerformanceCounter(&t1); ms += (t1.QuadPart - t0.QuadPart) * 1e3 / q.QuadPart;
        if (FAILED(hr) || FAILED(h2)) { printf("picture %u: submit %08lx end %08lx\n", pic, hr, h2); return 1; }
        if (o && pic < keep) {
            D3D11_MAPPED_SUBRESOURCE m;
            ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)st, 0, 0, 0, 0, (ID3D11Resource *)t, pic % SLICES, NULL);
            hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
            if (FAILED(hr)) { printf("map %08lx\n", hr); return 1; }
            for (i = 0; i < h + h / 2; i++) fwrite((char *)m.pData + i * m.RowPitch, 1, w, o);
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        }
        pic++;
    }
    if (o) fclose(o);
    printf("%u pictures, %.2f ms each; device %08lx\n", pic, pic ? ms / pic : 0, ID3D11Device_GetDeviceRemovedReason(dev));
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    IDXGIFactory1 *f; IDXGIAdapter1 *a, *pick = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return 1;
    for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        IDXGIAdapter1_GetDesc1(a, &d);
        if (!pick && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) { pick = a; printf("adapter %ls\n", d.Description); }
    }
    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL; D3D_FEATURE_LEVEL fl = 0;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                                   D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                                   D3D11_SDK_VERSION, &dev, &fl, &ctx);
    printf("device %08lx level %x\n", hr, fl);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
        printf("without video: %08lx level %x\n", hr, fl);
        if (FAILED(hr)) return 1;
    }
    D3D11_FEATURE_DATA_D3D11_OPTIONS o = { 0 };
    hr = ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o);
    printf("options %08lx: discard %d clearview %d cb offsets %d partial %d no-overwrite %d\n", hr, o.DiscardAPIsSeenByDriver,
           o.ClearView, o.ConstantBufferOffsetting, o.ConstantBufferPartialUpdate, o.MapNoOverwriteOnDynamicConstantBuffer);
    UINT s = 0; hr = ID3D11Device_CheckFormatSupport(dev, DXGI_FORMAT_NV12, &s); printf("NV12 %08lx support %08x\n", hr, s);
    ID3D11VideoDevice *v = NULL;
    hr = ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&v);
    printf("video device %08lx\n", hr);
    if (FAILED(hr)) return 2;
    UINT n = ID3D11VideoDevice_GetVideoDecoderProfileCount(v);
    printf("%u profiles\n", n);
    for (UINT i = 0; i < n; i++) {
        GUID g; BOOL ok = 0; UINT c = 0;
        ID3D11VideoDevice_GetVideoDecoderProfile(v, i, &g);
        ID3D11VideoDevice_CheckVideoDecoderFormat(v, &g, DXGI_FORMAT_NV12, &ok);
        D3D11_VIDEO_DECODER_DESC d = { g, 1280, 720, DXGI_FORMAT_NV12 };
        hr = ID3D11VideoDevice_GetVideoDecoderConfigCount(v, &d, &c);
        printf("%08lx-%04x: NV12 %d, configs %u (%08lx)\n", g.Data1, g.Data2, ok, c, hr);
        for (UINT k = 0; k < c; k++) {
            D3D11_VIDEO_DECODER_CONFIG cf; ID3D11VideoDecoder *dec = NULL;
            hr = ID3D11VideoDevice_GetVideoDecoderConfig(v, &d, k, &cf);
            printf("  config %u: %08lx raw %u buffers %u\n", k, hr, cf.ConfigBitstreamRaw, cf.ConfigMinRenderTargetBuffCount);
            hr = ID3D11VideoDevice_CreateVideoDecoder(v, &d, &cf, &dec);
            printf("  decoder %08lx\n", hr);
            if (SUCCEEDED(hr)) ID3D11VideoDecoder_Release(dec);
        }
    }
    if (argc > 3) {
        const int nine = strstr(argv[1], ".vp9") != NULL;
        const GUID g = nine ? D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0 : D3D11_DECODER_PROFILE_H264_VLD_NOFGT;
        D3D11_VIDEO_DECODER_DESC d = { g, atoi(argv[2]), atoi(argv[3]), DXGI_FORMAT_NV12 };
        D3D11_VIDEO_DECODER_CONFIG cf; ID3D11VideoDecoder *dec = NULL;
        ID3D11VideoDevice_GetVideoDecoderConfig(v, &d, 0, &cf);
        hr = ID3D11VideoDevice_CreateVideoDecoder(v, &d, &cf, &dec);
        printf("decoder %ux%u %08lx\n", d.SampleWidth, d.SampleHeight, hr);
        if (FAILED(hr)) return 3;
        const int r = (nine ? play9 : play)(dev, ctx, v, dec, &g, argc, argv);
        ID3D11VideoDecoder_Release(dec);
        return r;
    }
    return 0;
}
