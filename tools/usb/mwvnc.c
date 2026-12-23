#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define INITGUID
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <bcrypt.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>
#include <share.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include "../../drivers/MwGpuKmd/MwUapi.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "wtsapi32.lib")

static FILE *g_log;
static CRITICAL_SECTION g_loglock;
static void lg(const char *fmt, ...)
{
    va_list ap;
    SYSTEMTIME t; GetLocalTime(&t);
    char buf[1024];
    va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    EnterCriticalSection(&g_loglock);
    if (g_log) { fprintf(g_log, "%02d:%02d:%02d.%03d [%lu] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId(), buf); fflush(g_log); }
    printf("%s\n", buf);
    LeaveCriticalSection(&g_loglock);
}

static int des_ecb(const uint8_t key8[8], const uint8_t *in, uint8_t *out, ULONG n, int encrypt)
{
    BCRYPT_ALG_HANDLE alg = NULL; BCRYPT_KEY_HANDLE k = NULL;
    uint8_t key[8];
    for (int i = 0; i < 8; i++) {
        uint8_t b = key8[i], r = 0;
        for (int j = 0; j < 8; j++) if (b & (1 << j)) r |= (uint8_t)(0x80 >> j);
        key[i] = r;
    }
    ULONG got = 0;
    int ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_DES_ALGORITHM, NULL, 0) == 0 &&
             BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof(BCRYPT_CHAIN_MODE_ECB), 0) == 0 &&
             BCryptGenerateSymmetricKey(alg, &k, NULL, 0, key, 8, 0) == 0 &&
             (encrypt ? BCryptEncrypt(k, (PUCHAR)in, n, NULL, NULL, 0, out, n, &got, 0)
                      : BCryptDecrypt(k, (PUCHAR)in, n, NULL, NULL, 0, out, n, &got, 0)) == 0;
    if (k) BCryptDestroyKey(k);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

static uint8_t g_pw[8];
static int g_havepw;
static void load_password(void)
{
    static const char *keys[] = { "SOFTWARE\\mwvnc", "SOFTWARE\\TightVNC\\Server" };
    static const uint8_t fixed[8] = { 23, 82, 107, 6, 35, 78, 88, 7 };
    for (int i = 0; i < 2; i++) {
        uint8_t enc[8]; DWORD n = sizeof enc, type = 0;
        if (RegGetValueA(HKEY_LOCAL_MACHINE, keys[i], "Password", RRF_RT_REG_BINARY, &type, enc, &n) == 0 && n == 8 &&
            des_ecb(fixed, enc, g_pw, 8, 0)) {
            g_havepw = 1; lg("password from HKLM\\%s", keys[i]); return;
        }
    }
    lg("no password configured: refusing connections");
}

static CRITICAL_SECTION g_fblock;
static uint32_t *g_fb;
static int g_w, g_h;
static volatile LONG g_fbgen;
#define TILE 64
static uint8_t *g_dirty;
static int g_tw, g_th;
static HANDLE g_changed;

static uint32_t *g_cur; static uint8_t *g_curmask;
static int g_curw, g_curh, g_curhx, g_curhy;
static volatile LONG g_curgen;

#define MAXCLIENTS 8
static volatile LONG g_clientbits;

static void mark_dirty(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    int x0 = x / TILE, y0 = y / TILE, x1 = (x + w - 1) / TILE, y1 = (y + h - 1) / TILE;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= g_tw) x1 = g_tw - 1;
    if (y1 >= g_th) y1 = g_th - 1;
    uint8_t bits = (uint8_t)g_clientbits;
    for (int ty = y0; ty <= y1; ty++)
        for (int tx = x0; tx <= x1; tx++) g_dirty[ty * g_tw + tx] |= bits;
}

static void fb_resize(int w, int h)
{
    free(g_fb); free(g_dirty);
    g_w = w; g_h = h;
    g_fb = (uint32_t *)calloc((size_t)w * h, 4);
    g_tw = (w + TILE - 1) / TILE; g_th = (h + TILE - 1) / TILE;
    g_dirty = (uint8_t *)calloc((size_t)g_tw * g_th, 1);
    InterlockedIncrement(&g_fbgen);
    lg("frame buffer %dx%d", w, h);
}

static char g_deskname[64];
static int follow_input_desktop(void)
{
    HDESK d = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!d) return 0;
    char name[64] = ""; DWORD n;
    GetUserObjectInformationA(d, UOI_NAME, name, sizeof name, &n);
    HDESK cur = GetThreadDesktop(GetCurrentThreadId());
    char curname[64] = "";
    GetUserObjectInformationA(cur, UOI_NAME, curname, sizeof curname, &n);
    if (!strcmp(name, curname)) { CloseDesktop(d); return 0; }
    if (!SetThreadDesktop(d)) { CloseDesktop(d); return 0; }
    strcpy(g_deskname, name);
    return 1;
}

static ID3D11Device *g_dev; static ID3D11DeviceContext *g_ctx;
static IDXGIOutputDuplication *g_dup;
static ID3D11Texture2D *g_stage;
static DXGI_OUTDUPL_DESC g_ddesc;
static int g_iw, g_ih;

static void dup_release(void)
{
    if (g_stage) { ID3D11Texture2D_Release(g_stage); g_stage = NULL; }
    if (g_dup) { IDXGIOutputDuplication_Release(g_dup); g_dup = NULL; }
    if (g_ctx) { ID3D11DeviceContext_Release(g_ctx); g_ctx = NULL; }
    if (g_dev) { ID3D11Device_Release(g_dev); g_dev = NULL; }
}

static int dup_create(void)
{
    IDXGIFactory1 *f = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return 0;
    IDXGIAdapter1 *a = NULL; IDXGIOutput *o = NULL;
    for (UINT i = 0; !o && IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        if (IDXGIAdapter1_EnumOutputs(a, 0, &o) != S_OK) { IDXGIAdapter1_Release(a); a = NULL; o = NULL; }
    }
    IDXGIFactory1_Release(f);
    if (!o) { lg("no display output"); return 0; }
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &g_dev, NULL, &g_ctx);
    IDXGIAdapter1_Release(a);
    if (FAILED(hr)) { lg("D3D11CreateDevice %08lx", hr); IDXGIOutput_Release(o); return 0; }
    IDXGIOutput1 *o1 = NULL;
    hr = IDXGIOutput_QueryInterface(o, &IID_IDXGIOutput1, (void **)&o1);
    IDXGIOutput_Release(o);
    if (FAILED(hr)) { dup_release(); return 0; }
    hr = IDXGIOutput1_DuplicateOutput(o1, (IUnknown *)g_dev, &g_dup);
    IDXGIOutput1_Release(o1);
    if (FAILED(hr)) { lg("DuplicateOutput %08lx", hr); dup_release(); return 0; }
    IDXGIOutputDuplication_GetDesc(g_dup, &g_ddesc);
    g_iw = g_ih = 0;
    lg("duplicating mode %ux%u, rotation %d, on desktop %s", g_ddesc.ModeDesc.Width, g_ddesc.ModeDesc.Height, g_ddesc.Rotation, g_deskname);
    return 1;
}

static int stage_for(ID3D11Texture2D *tex)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(tex, &td);
    if (g_stage && (int)td.Width == g_iw && (int)td.Height == g_ih) return 1;
    if (g_stage) { ID3D11Texture2D_Release(g_stage); g_stage = NULL; }
    g_iw = td.Width; g_ih = td.Height;
    td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
    td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.BindFlags = 0; td.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_stage))) { lg("staging texture failed"); return 0; }
    int rot = g_ddesc.Rotation == DXGI_MODE_ROTATION_ROTATE90 || g_ddesc.Rotation == DXGI_MODE_ROTATION_ROTATE270;
    int dw = rot ? g_ih : g_iw, dh = rot ? g_iw : g_ih;
    EnterCriticalSection(&g_fblock);
    if (g_w != dw || g_h != dh) fb_resize(dw, dh);
    LeaveCriticalSection(&g_fblock);
    lg("image %dx%d (format %d) -> desktop %dx%d", g_iw, g_ih, td.Format, dw, dh);
    return 2;
}

static RECT img_to_desk(RECT r)
{
    RECT o = r;
    switch (g_ddesc.Rotation) {
    case DXGI_MODE_ROTATION_ROTATE90:  o.left = g_ih - r.bottom; o.right = g_ih - r.top; o.top = r.left; o.bottom = r.right; break;
    case DXGI_MODE_ROTATION_ROTATE180: o.left = g_iw - r.right; o.right = g_iw - r.left; o.top = g_ih - r.bottom; o.bottom = g_ih - r.top; break;
    case DXGI_MODE_ROTATION_ROTATE270: o.left = r.top; o.right = r.bottom; o.top = g_iw - r.right; o.bottom = g_iw - r.left; break;
    default: break;
    }
    return o;
}

static void copy_rect(const uint8_t *src, UINT pitch, RECT r)
{
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > g_iw) r.right = g_iw;
    if (r.bottom > g_ih) r.bottom = g_ih;
    int rot = g_ddesc.Rotation;
    for (int y = r.top; y < r.bottom; y++) {
        const uint32_t *s = (const uint32_t *)(src + (size_t)y * pitch);
        if (rot == DXGI_MODE_ROTATION_IDENTITY || rot == DXGI_MODE_ROTATION_UNSPECIFIED) {
            memcpy(g_fb + (size_t)y * g_w + r.left, s + r.left, (size_t)(r.right - r.left) * 4);
        } else if (rot == DXGI_MODE_ROTATION_ROTATE90) {
            for (int x = r.left; x < r.right; x++) g_fb[(size_t)x * g_w + (g_ih - 1 - y)] = s[x];
        } else if (rot == DXGI_MODE_ROTATION_ROTATE270) {
            for (int x = r.left; x < r.right; x++) g_fb[(size_t)(g_iw - 1 - x) * g_w + y] = s[x];
        } else {
            for (int x = r.left; x < r.right; x++) g_fb[(size_t)(g_ih - 1 - y) * g_w + (g_iw - 1 - x)] = s[x];
        }
    }
    RECT d = img_to_desk(r);
    mark_dirty(d.left, d.top, d.right - d.left, d.bottom - d.top);
}

static void take_pointer(DXGI_OUTDUPL_FRAME_INFO *fi)
{
    if (!fi->PointerShapeBufferSize) return;
    static uint8_t *buf; static UINT cap;
    if (cap < fi->PointerShapeBufferSize) { free(buf); cap = fi->PointerShapeBufferSize; buf = (uint8_t *)malloc(cap); }
    UINT need = 0; DXGI_OUTDUPL_POINTER_SHAPE_INFO si;
    if (FAILED(IDXGIOutputDuplication_GetFramePointerShape(g_dup, cap, buf, &need, &si))) return;
    int w = si.Width, h = si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ? si.Height / 2 : si.Height;
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return;
    uint32_t *px = (uint32_t *)calloc((size_t)w * h, 4);
    int mb = (w + 7) / 8;
    uint8_t *mask = (uint8_t *)calloc((size_t)mb * h, 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int opaque = 0; uint32_t c = 0;
            if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                int and_ = (buf[y * si.Pitch + x / 8] >> (7 - x % 8)) & 1;
                int xor_ = (buf[(y + h) * si.Pitch + x / 8] >> (7 - x % 8)) & 1;
                if (!and_) { opaque = 1; c = xor_ ? 0xFFFFFF : 0; }
                else if (xor_) { opaque = 1; c = 0; }
            } else {
                uint32_t v = *(uint32_t *)(buf + y * si.Pitch + x * 4);
                if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) { opaque = (v >> 24) > 127; c = v & 0xFFFFFF; }
                else { opaque = !(v >> 24); c = v & 0xFFFFFF; }
            }
            px[y * w + x] = c;
            if (opaque) mask[y * mb + x / 8] |= (uint8_t)(0x80 >> (x % 8));
        }
    EnterCriticalSection(&g_fblock);
    free(g_cur); free(g_curmask);
    g_cur = px; g_curmask = mask; g_curw = w; g_curh = h; g_curhx = si.HotSpot.x; g_curhy = si.HotSpot.y;
    InterlockedIncrement(&g_curgen);
    LeaveCriticalSection(&g_fblock);
    SetEvent(g_changed);
}

static D3DKMT_HANDLE g_kad;
static int panel_escape(MW_ESC_SCREEN *e)
{
    D3DKMT_ESCAPE esc = { 0 };
    esc.hAdapter = g_kad;
    esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    esc.pPrivateDriverData = e;
    esc.PrivateDriverDataSize = sizeof(*e);
    e->Hdr.Magic = MW_ESCAPE_MAGIC; e->Hdr.Op = MW_ESC_READ_SCREEN; e->Hdr.Status = -1;
    return D3DKMTEscape(&esc) >= 0 && e->Hdr.Status == 0;
}
static int panel_open(void)
{
    static int tried;
    if (g_kad) return 1;
    if (tried++ >= 10) return 0;
    D3DKMT_ENUMADAPTERS2 ea = { 0 };
    if (D3DKMTEnumAdapters2(&ea) < 0 || !ea.NumAdapters) return 0;
    D3DKMT_ADAPTERINFO *ai = (D3DKMT_ADAPTERINFO *)calloc(ea.NumAdapters, sizeof(*ai));
    ea.pAdapters = ai;
    if (D3DKMTEnumAdapters2(&ea) >= 0)
        for (ULONG i = 0; i < ea.NumAdapters && !g_kad; i++) {
            MW_ESC_SCREEN e = { 0 };
            g_kad = ai[i].hAdapter;
            if (!panel_escape(&e) || !e.Width) g_kad = 0;
            else lg("panel picture from the GPU driver: %ux%u", e.Width, e.Height);
        }
    for (ULONG i = 0; i < ea.NumAdapters; i++)
        if (ai[i].hAdapter != g_kad) { D3DKMT_CLOSEADAPTER ca = { ai[i].hAdapter }; D3DKMTCloseAdapter(&ca); }
    free(ai);
    if (!g_kad && tried == 10) lg("no GPU driver panel picture (MW_ESC_READ_SCREEN)");
    return g_kad != 0;
}
static int viewer_waits(void);
static volatile LONG g_fresh;
static double ms_now(void)
{
    static LARGE_INTEGER f; LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}
static int take_changes(const uint8_t *src, UINT pitch)
{
    int n = 0;
    for (int ty = 0; ty < g_th; ty++)
        for (int tx = 0; tx < g_tw; tx++) {
            int x = tx * TILE, y = ty * TILE;
            int w = g_w - x < TILE ? g_w - x : TILE, h = g_h - y < TILE ? g_h - y : TILE;
            int j = 0;
            while (j < h && !memcmp(g_fb + (size_t)(y + j) * g_w + x, src + (size_t)(y + j) * pitch + x * 4, (size_t)w * 4)) j++;
            if (j == h) continue;
            for (; j < h; j++) memcpy(g_fb + (size_t)(y + j) * g_w + x, src + (size_t)(y + j) * pitch + x * 4, (size_t)w * 4);
            mark_dirty(x, y, w, h);
            n++;
        }
    return n;
}
static void panel_poll(void)
{
    static uint8_t *buf; static size_t cap; static ULONG seen = ~0u;
    static double next, since, tread, tdiff; static int reads, tiles;
    double now = ms_now();
    if (now < next || (g_fresh && !viewer_waits()) || !panel_open()) return;
    MW_ESC_SCREEN e = { 0 };
    if (!panel_escape(&e) || !e.Width) { next = now + 150; return; }
    if (e.Frames == seen && g_w == (int)e.Width && g_h == (int)e.Height) { g_fresh = 1; return; }
    size_t need = (size_t)e.Width * 4 * e.Height;
    if (cap < need) { free(buf); buf = (uint8_t *)malloc(need); cap = buf ? need : 0; if (!buf) return; }
    e.Va = (ULONG_PTR)buf; e.Size = need; e.Pitch = e.Width * 4;
    now = ms_now();
    if (!panel_escape(&e)) { next = now + 150; return; }
    double got = ms_now();
    next = got + ((got - now) * 2 > 16 ? (got - now) * 2 : 16);
    seen = e.Frames;
    EnterCriticalSection(&g_fblock);
    if (g_w != (int)e.Width || g_h != (int)e.Height) fb_resize(e.Width, e.Height);
    g_iw = g_ih = 0;
    int n = take_changes(buf, e.Pitch);
    LeaveCriticalSection(&g_fblock);
    g_fresh = 1;
    static int logged;
    if (logged++ < 3) lg("panel picture %ux%u, frame %u", e.Width, e.Height, e.Frames);
    reads++; tiles += n; tread += got - now; tdiff += ms_now() - got;
    if (reads == 1) since = now;
    if (reads == 300) {
        lg("300 pictures in %.1f s: reading %.1f ms, comparing %.1f ms, %d of %d tiles new each", (ms_now() - since) / 1000,
           tread / reads, tdiff / reads, tiles / reads, g_tw * g_th);
        reads = tiles = 0; tread = tdiff = 0;
    }
    if (n) SetEvent(g_changed);
}

typedef struct client client_t;
static client_t *g_clients[MAXCLIENTS];

static volatile LONG g_stop;
static DWORD WINAPI capture_thread(LPVOID p)
{
    (void)p;
    int fails = 0, framefails = 0, okframes = 0;
    DWORD paneluntil = 0;
    while (!g_stop) {
        int any = 0;
        for (int i = 0; i < MAXCLIENTS; i++) any |= g_clients[i] != NULL;
        if (!any) { if (g_dup) dup_release(); g_fresh = 0; Sleep(100); continue; }
        if (follow_input_desktop() && g_dup) { lg("input desktop now %s", g_deskname); dup_release(); }
        if (!paneluntil && !getenv("MWVNC_DUP") && panel_open()) {
            lg("the GPU driver's panel picture is used"); dup_release(); paneluntil = 1;
        }
        if (paneluntil) { panel_poll(); Sleep(5); continue; }
        if (!g_dup) { if (!dup_create()) { panel_poll(); Sleep(fails++ < 10 ? 150 : 1000); continue; } okframes = 0; }
        fails = 0;
        DXGI_OUTDUPL_FRAME_INFO fi; IDXGIResource *res = NULL;
        HRESULT hr = IDXGIOutputDuplication_AcquireNextFrame(g_dup, 100, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) { if (!g_stage) panel_poll(); continue; }
        if (FAILED(hr)) {
            lg("AcquireNextFrame %08lx: recreating", hr); dup_release();
            if (++framefails >= 3) {
                lg("duplication keeps failing: the GPU driver's panel picture from now on");
                framefails = 0; paneluntil = 1;
            }
            continue;
        }
        g_fresh = 1;
        if (++okframes >= 2) framefails = 0;
        if (!g_stage) fi.LastPresentTime.QuadPart = fi.LastPresentTime.QuadPart ? fi.LastPresentTime.QuadPart : 1;
        take_pointer(&fi);
        if (fi.LastPresentTime.QuadPart) {
            ID3D11Texture2D *tex = NULL;
            IDXGIResource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&tex);
            static uint8_t *meta; static UINT metacap;
            UINT mneed = fi.TotalMetadataBufferSize;
            if (metacap < mneed) { free(meta); metacap = mneed; meta = (uint8_t *)malloc(metacap); }
            UINT nmove = 0, ndirty = 0;
            DXGI_OUTDUPL_MOVE_RECT *mv = (DXGI_OUTDUPL_MOVE_RECT *)meta;
            if (mneed && SUCCEEDED(IDXGIOutputDuplication_GetFrameMoveRects(g_dup, metacap, mv, &nmove))) nmove /= sizeof *mv; else nmove = 0;
            RECT *dr = (RECT *)(meta + nmove * sizeof *mv);
            UINT left = metacap - nmove * (UINT)sizeof *mv;
            if (mneed && SUCCEEDED(IDXGIOutputDuplication_GetFrameDirtyRects(g_dup, left, dr, &ndirty))) ndirty /= sizeof(RECT); else ndirty = 0;
            int st = tex ? stage_for(tex) : 0;
            if (st == 2) mneed = 0;
            if (tex && st) {
                ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_stage, (ID3D11Resource *)tex);
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_stage, 0, D3D11_MAP_READ, 0, &m))) {
                    EnterCriticalSection(&g_fblock);
                    for (UINT i = 0; i < nmove; i++) copy_rect((const uint8_t *)m.pData, m.RowPitch, mv[i].DestinationRect);
                    for (UINT i = 0; i < ndirty; i++) copy_rect((const uint8_t *)m.pData, m.RowPitch, dr[i]);
                    if (!mneed) { RECT all = { 0, 0, g_iw, g_ih }; copy_rect((const uint8_t *)m.pData, m.RowPitch, all); }
                    LeaveCriticalSection(&g_fblock);
                    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_stage, 0);
                    SetEvent(g_changed);
                }
                ID3D11Texture2D_Release(tex);
            }
        }
        if (res) IDXGIResource_Release(res);
        IDXGIOutputDuplication_ReleaseFrame(g_dup);
    }
    dup_release();
    return 0;
}

typedef struct { IWICImagingFactory *f; uint8_t *bgr; size_t bgrcap; } jpeg_t;

static int jpeg_encode(jpeg_t *j, const uint32_t *px, int stride, int w, int h, int quality, uint8_t **out, ULONG *outn)
{
    size_t need = (size_t)w * h * 3;
    if (j->bgrcap < need) { free(j->bgr); j->bgr = (uint8_t *)malloc(need); j->bgrcap = need; }
    for (int y = 0; y < h; y++) {
        const uint32_t *s = px + (size_t)y * stride; uint8_t *d = j->bgr + (size_t)y * w * 3;
        for (int x = 0; x < w; x++) { uint32_t v = s[x]; d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16); d += 3; }
    }
    IStream *st = NULL; IWICBitmapEncoder *enc = NULL; IWICBitmapFrameEncode *fr = NULL; IPropertyBag2 *pb = NULL;
    int ok = 0;
    if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &st))) return 0;
    if (FAILED(IWICImagingFactory_CreateEncoder(j->f, &GUID_ContainerFormatJpeg, NULL, &enc))) goto done;
    if (FAILED(IWICBitmapEncoder_Initialize(enc, st, WICBitmapEncoderNoCache))) goto done;
    if (FAILED(IWICBitmapEncoder_CreateNewFrame(enc, &fr, &pb))) goto done;
    {
        PROPBAG2 opt = { 0 }; VARIANT v; VariantInit(&v);
        opt.pstrName = L"ImageQuality"; v.vt = VT_R4; v.fltVal = quality / 100.0f;
        IPropertyBag2_Write(pb, 1, &opt, &v);
    }
    if (FAILED(IWICBitmapFrameEncode_Initialize(fr, pb))) goto done;
    IWICBitmapFrameEncode_SetSize(fr, w, h);
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    IWICBitmapFrameEncode_SetPixelFormat(fr, &pf);
    if (!IsEqualGUID(&pf, &GUID_WICPixelFormat24bppBGR)) goto done;
    if (FAILED(IWICBitmapFrameEncode_WritePixels(fr, h, w * 3, (UINT)need, j->bgr))) goto done;
    if (FAILED(IWICBitmapFrameEncode_Commit(fr)) || FAILED(IWICBitmapEncoder_Commit(enc))) goto done;
    {
        HGLOBAL hg; STATSTG ss;
        if (SUCCEEDED(GetHGlobalFromStream(st, &hg)) && SUCCEEDED(IStream_Stat(st, &ss, STATFLAG_NONAME))) {
            *outn = ss.cbSize.LowPart;
            *out = (uint8_t *)malloc(*outn);
            memcpy(*out, GlobalLock(hg), *outn); GlobalUnlock(hg);
            ok = 1;
        }
    }
done:
    if (pb) IPropertyBag2_Release(pb);
    if (fr) IWICBitmapFrameEncode_Release(fr);
    if (enc) IWICBitmapEncoder_Release(enc);
    IStream_Release(st);
    return ok;
}

static void send_mouse(int mask, int x, int y, int prev)
{
    INPUT in[4]; int n = 0;
    memset(in, 0, sizeof in);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (vw <= 1 || vh <= 1) { vw = g_w; vh = g_h; vx = vy = 0; }
    in[n].type = INPUT_MOUSE;
    in[n].mi.dx = (LONG)(((int64_t)(x - vx) * 65535) / (vw - 1));
    in[n].mi.dy = (LONG)(((int64_t)(y - vy) * 65535) / (vh - 1));
    in[n].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    static const DWORD down[3] = { MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_RIGHTDOWN };
    static const DWORD up[3] = { MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_RIGHTUP };
    for (int b = 0; b < 3; b++)
        if ((mask ^ prev) & (1 << b)) in[n].mi.dwFlags |= (mask & (1 << b)) ? down[b] : up[b];
    n++;
    for (int b = 3; b < 7; b++)
        if ((mask & (1 << b)) && !(prev & (1 << b))) {
            in[n].type = INPUT_MOUSE;
            in[n].mi.dwFlags = b < 5 ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
            in[n].mi.mouseData = (DWORD)((b == 3 || b == 6) ? WHEEL_DELTA : -WHEEL_DELTA);
            if (++n == 4) break;
        }
    SendInput(n, in, sizeof(INPUT));
}

static int g_ctrl, g_alt;
static void send_key(uint32_t ks, int downflag)
{
    static const struct { uint32_t ks; WORD vk; int ext; } map[] = {
        { 0xff08, VK_BACK, 0 }, { 0xff09, VK_TAB, 0 }, { 0xff0d, VK_RETURN, 0 }, { 0xff1b, VK_ESCAPE, 0 },
        { 0xff13, VK_PAUSE, 0 }, { 0xff14, VK_SCROLL, 0 }, { 0xff61, VK_SNAPSHOT, 1 }, { 0xffff, VK_DELETE, 1 },
        { 0xff50, VK_HOME, 1 }, { 0xff51, VK_LEFT, 1 }, { 0xff52, VK_UP, 1 }, { 0xff53, VK_RIGHT, 1 },
        { 0xff54, VK_DOWN, 1 }, { 0xff55, VK_PRIOR, 1 }, { 0xff56, VK_NEXT, 1 }, { 0xff57, VK_END, 1 },
        { 0xff63, VK_INSERT, 1 }, { 0xff67, VK_APPS, 1 }, { 0xff7f, VK_NUMLOCK, 1 }, { 0xffe5, VK_CAPITAL, 0 },
        { 0xffe1, VK_LSHIFT, 0 }, { 0xffe2, VK_RSHIFT, 0 }, { 0xffe3, VK_LCONTROL, 0 }, { 0xffe4, VK_RCONTROL, 1 },
        { 0xffe9, VK_LMENU, 0 }, { 0xffea, VK_RMENU, 1 }, { 0xffe7, VK_LMENU, 0 }, { 0xffe8, VK_RMENU, 1 },
        { 0xffeb, VK_LWIN, 1 }, { 0xffec, VK_RWIN, 1 }, { 0xff8d, VK_RETURN, 1 }, { 0xffaa, VK_MULTIPLY, 0 },
        { 0xffab, VK_ADD, 0 }, { 0xffad, VK_SUBTRACT, 0 }, { 0xffae, VK_DECIMAL, 0 }, { 0xffaf, VK_DIVIDE, 1 },
        { 0xff95, VK_HOME, 0 }, { 0xff96, VK_LEFT, 0 }, { 0xff97, VK_UP, 0 }, { 0xff98, VK_RIGHT, 0 },
        { 0xff99, VK_DOWN, 0 }, { 0xff9a, VK_PRIOR, 0 }, { 0xff9b, VK_NEXT, 0 }, { 0xff9c, VK_END, 0 },
        { 0xff9e, VK_INSERT, 0 }, { 0xff9f, VK_DELETE, 0 },
    };
    WORD vk = 0; int ext = 0;
    if (ks >= 0xffbe && ks <= 0xffc9) vk = (WORD)(VK_F1 + (ks - 0xffbe));
    else if (ks >= 0xffb0 && ks <= 0xffb9) vk = (WORD)(VK_NUMPAD0 + (ks - 0xffb0));
    else for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) if (map[i].ks == ks) { vk = map[i].vk; ext = map[i].ext; break; }
    INPUT in; memset(&in, 0, sizeof in);
    in.type = INPUT_KEYBOARD;
    if (!vk) {
        WCHAR ch = 0;
        if (ks >= 0x20 && ks <= 0xff) ch = (WCHAR)ks;
        else if ((ks & 0xff000000) == 0x01000000) ch = (WCHAR)(ks & 0xffff);
        if (!ch) return;
        SHORT s = VkKeyScanW(ch);
        if (s != -1 && (ch < 0x80 || (g_ctrl || g_alt))) vk = (WORD)(s & 0xff);
        else { in.ki.wScan = ch; in.ki.dwFlags = KEYEVENTF_UNICODE | (downflag ? 0 : KEYEVENTF_KEYUP); SendInput(1, &in, sizeof in); return; }
    }
    if (vk == VK_LCONTROL || vk == VK_RCONTROL) g_ctrl = downflag;
    if (vk == VK_LMENU || vk == VK_RMENU) g_alt = downflag;
    if (vk == VK_DELETE && downflag && g_ctrl && g_alt) {
        typedef VOID (WINAPI *SENDSAS)(BOOL);
        HMODULE m = LoadLibraryA("sas.dll");
        SENDSAS f = m ? (SENDSAS)GetProcAddress(m, "SendSAS") : NULL;
        if (f) { f(FALSE); lg("SendSAS"); return; }
    }
    in.ki.wVk = vk;
    in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = (ext ? KEYEVENTF_EXTENDEDKEY : 0) | (downflag ? 0 : KEYEVENTF_KEYUP);
    SendInput(1, &in, sizeof in);
}

typedef struct client {
    SOCKET s; int id; uint8_t bit;
    int bpp, bigendian, rs, gs, bs, rmax, gmax, bmax;
    int tight, jpegq, richcursor, copyrect, desktopsize;
    volatile LONG want; int full;
    RECT req;
    LONG fbgen, curgen;
    int mask; int lastx, lasty;
    jpeg_t jpeg;
    uint8_t *out; size_t outn, outcap;
} client_t;

static int recvn(SOCKET s, void *p, int n)
{
    for (int got = 0; got < n; ) {
        int r = recv(s, (char *)p + got, n - got, 0);
        if (r <= 0) return 0;
        got += r;
    }
    return 1;
}
static void put(client_t *c, const void *p, size_t n)
{
    if (c->outn + n > c->outcap) { c->outcap = (c->outn + n) * 2; c->out = (uint8_t *)realloc(c->out, c->outcap); }
    memcpy(c->out + c->outn, p, n); c->outn += n;
}
static void put8(client_t *c, uint8_t v) { put(c, &v, 1); }
static void put16(client_t *c, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; put(c, b, 2); }
static void put32(client_t *c, uint32_t v) { uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v }; put(c, b, 4); }
static int flush(client_t *c)
{
    size_t off = 0;
    while (off < c->outn) {
        int w = send(c->s, (const char *)c->out + off, (int)(c->outn - off > 1 << 20 ? 1 << 20 : c->outn - off), 0);
        if (w <= 0) return 0;
        off += w;
    }
    c->outn = 0;
    return 1;
}
static void rect_hdr(client_t *c, int x, int y, int w, int h, int32_t enc)
{
    put16(c, (uint16_t)x); put16(c, (uint16_t)y); put16(c, (uint16_t)w); put16(c, (uint16_t)h); put32(c, (uint32_t)enc);
}

static void put_pixel(client_t *c, uint32_t v)
{
    uint32_t r = (v >> 16) & 0xff, g = (v >> 8) & 0xff, b = v & 0xff;
    uint32_t p = ((r * c->rmax / 255) << c->rs) | ((g * c->gmax / 255) << c->gs) | ((b * c->bmax / 255) << c->bs);
    uint8_t o[4];
    int n = c->bpp / 8;
    for (int i = 0; i < n; i++) o[c->bigendian ? n - 1 - i : i] = (uint8_t)(p >> (8 * i));
    put(c, o, n);
}
static int native_format(client_t *c)
{
    return c->bpp == 32 && !c->bigendian && c->rs == 16 && c->gs == 8 && c->bs == 0 && c->rmax == 255 && c->gmax == 255 && c->bmax == 255;
}

static void put_compact(client_t *c, uint32_t n)
{
    put8(c, (uint8_t)((n & 0x7f) | (n > 0x7f ? 0x80 : 0)));
    if (n > 0x7f) { put8(c, (uint8_t)(((n >> 7) & 0x7f) | (n > 0x3fff ? 0x80 : 0))); if (n > 0x3fff) put8(c, (uint8_t)(n >> 14)); }
}

static int encode_rect(client_t *c, const uint32_t *px, int sw, int x, int y, int w, int h)
{
    const uint32_t *p0 = px + (size_t)y * sw + x;
    uint32_t first = p0[0] & 0xffffff; int solid = 1;
    for (int j = 0; j < h && solid; j++) { const uint32_t *r = p0 + (size_t)j * sw; for (int i = 0; i < w; i++) if ((r[i] & 0xffffff) != first) { solid = 0; break; } }
    if (c->tight && solid) {
        rect_hdr(c, x, y, w, h, 7); put8(c, 0x80);
        put8(c, (uint8_t)(first >> 16)); put8(c, (uint8_t)(first >> 8)); put8(c, (uint8_t)first);
        return 1;
    }
    if (c->tight && c->jpegq >= 0 && w * h >= 64 * 64 && c->bpp == 32) {
        uint8_t *jp = NULL; ULONG jn = 0;
        static const int q[10] = { 15, 25, 35, 45, 55, 65, 75, 82, 90, 95 };
        if (jpeg_encode(&c->jpeg, p0, sw, w, h, q[c->jpegq], &jp, &jn)) {
            rect_hdr(c, x, y, w, h, 7); put8(c, 0x90); put_compact(c, jn); put(c, jp, jn); free(jp);
            return 1;
        }
    }
    rect_hdr(c, x, y, w, h, 0);
    if (native_format(c)) for (int j = 0; j < h; j++) put(c, p0 + (size_t)j * sw, (size_t)w * 4);
    else for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) put_pixel(c, p0[(size_t)j * sw + i]);
    return 1;
}

static uint32_t *g_snap; static size_t g_snapcap;
static CRITICAL_SECTION g_snaplock;
static int send_update(client_t *c)
{
    typedef struct { int x, y, w, h; } R;
    static R rects[4096];
    int n = 0;
    EnterCriticalSection(&g_snaplock);
    EnterCriticalSection(&g_fblock);
    int w = g_w, h = g_h, resized = c->fbgen != g_fbgen, cursor = c->richcursor && c->curgen != g_curgen && g_cur;
    if (!w || !h) { LeaveCriticalSection(&g_fblock); LeaveCriticalSection(&g_snaplock); return 1; }
    if (resized) { c->fbgen = g_fbgen; c->full = 1; c->req.left = 0; c->req.top = 0; c->req.right = w; c->req.bottom = h; }
    for (int ty = 0; ty < g_th; ty++) {
        for (int tx = 0; tx < g_tw; ) {
            int dirty = c->full ? 1 : (g_dirty[ty * g_tw + tx] & c->bit);
            if (!dirty) { tx++; continue; }
            int sx = tx;
            while (tx < g_tw && (c->full || (g_dirty[ty * g_tw + tx] & c->bit))) { g_dirty[ty * g_tw + tx] &= (uint8_t)~c->bit; tx++; }
            R r = { sx * TILE, ty * TILE, (tx - sx) * TILE, TILE };
            if (r.x + r.w > w) r.w = w - r.x;
            if (r.y + r.h > h) r.h = h - r.y;
            int merged = 0;
            for (int k = n - 1; k >= 0 && rects[k].y + rects[k].h >= r.y; k--)
                if (rects[k].x == r.x && rects[k].w == r.w && rects[k].y + rects[k].h == r.y) { rects[k].h += r.h; merged = 1; break; }
            if (!merged && n < 4096) rects[n++] = r;
        }
    }
    c->full = 0;
    if (g_snapcap < (size_t)w * h) { free(g_snap); g_snapcap = (size_t)w * h; g_snap = (uint32_t *)malloc(g_snapcap * 4); }
    for (int i = 0; i < n; i++)
        for (int j = 0; j < rects[i].h; j++)
            memcpy(g_snap + (size_t)(rects[i].y + j) * w + rects[i].x, g_fb + (size_t)(rects[i].y + j) * w + rects[i].x, (size_t)rects[i].w * 4);
    uint32_t *cur = NULL; uint8_t *curmask = NULL; int cw = 0, ch = 0, chx = 0, chy = 0;
    if (cursor) {
        cw = g_curw; ch = g_curh; chx = g_curhx; chy = g_curhy; c->curgen = g_curgen;
        cur = (uint32_t *)malloc((size_t)cw * ch * 4); memcpy(cur, g_cur, (size_t)cw * ch * 4);
        curmask = (uint8_t *)malloc((size_t)(cw + 7) / 8 * ch); memcpy(curmask, g_curmask, (size_t)(cw + 7) / 8 * ch);
    }
    LeaveCriticalSection(&g_fblock);
    if (!n && !cursor && !resized) { LeaveCriticalSection(&g_snaplock); return 1; }
    int nout = 0;
    for (int i = 0; i < n; i++) nout += (rects[i].w + 2047) / 2048;
    InterlockedExchange(&c->want, 0);
    put8(c, 0); put8(c, 0);
    put16(c, (uint16_t)(nout + (cursor ? 1 : 0) + (resized && c->desktopsize ? 1 : 0)));
    if (resized && c->desktopsize) rect_hdr(c, 0, 0, w, h, -223);
    if (cursor) {
        rect_hdr(c, chx, chy, cw, ch, -239);
        for (int i = 0; i < cw * ch; i++) put_pixel(c, cur[i]);
        put(c, curmask, (size_t)(cw + 7) / 8 * ch);
        free(cur); free(curmask);
    }
    for (int i = 0; i < n; i++)
        for (int x = rects[i].x; x < rects[i].x + rects[i].w; x += 2048) {
            int rw = rects[i].x + rects[i].w - x; if (rw > 2048) rw = 2048;
            encode_rect(c, g_snap, w, x, rects[i].y, rw, rects[i].h);
        }
    LeaveCriticalSection(&g_snaplock);
    return flush(c);
}

static CRITICAL_SECTION g_clock;

static int viewer_waits(void)
{
    int w = 0;
    EnterCriticalSection(&g_clock);
    for (int i = 0; i < MAXCLIENTS; i++) w |= g_clients[i] && g_clients[i]->want;
    LeaveCriticalSection(&g_clock);
    return w;
}

static DWORD WINAPI client_sender(LPVOID p)
{
    client_t *c = (client_t *)p;
    while (c->s != INVALID_SOCKET) {
        if (!c->want) { Sleep(2); continue; }
        if (!c->full && !c->richcursor) { }
        if (!send_update(c)) break;
        if (c->want) WaitForSingleObject(g_changed, 10);
    }
    return 0;
}

static DWORD WINAPI client_thread(LPVOID p)
{
    client_t *c = (client_t *)p;
    SOCKET s = c->s;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&c->jpeg.f);
    char ver[13] = "RFB 003.008\n", cv[13] = { 0 };
    uint8_t b[64];
    HANDLE snd = NULL;
    send(s, ver, 12, 0);
    if (!recvn(s, cv, 12)) goto out;
    int minor = atoi(cv + 8);
    if (!g_havepw) {
        if (minor >= 7) { uint8_t z = 0; send(s, (char *)&z, 1, 0); }
        else { uint8_t z[4] = { 0 }; send(s, (char *)z, 4, 0); }
        goto out;
    }
    if (minor >= 7) {
        uint8_t t[2] = { 1, 2 }; send(s, (char *)t, 2, 0);
        if (!recvn(s, b, 1) || b[0] != 2) goto out;
    } else { uint8_t t[4] = { 0, 0, 0, 2 }; send(s, (char *)t, 4, 0); }
    {
        uint8_t chal[16], resp[16], want[16];
        BCryptGenRandom(NULL, chal, 16, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        send(s, (char *)chal, 16, 0);
        if (!recvn(s, resp, 16)) goto out;
        des_ecb(g_pw, chal, want, 16, 1);
        uint8_t res[4] = { 0, 0, 0, memcmp(resp, want, 16) ? 1u : 0u };
        send(s, (char *)res, 4, 0);
        if (res[3]) {
            lg("client %d: wrong password", c->id);
            if (minor >= 8) { const char m[] = "Authentication failed"; uint8_t l[4] = { 0, 0, 0, sizeof m - 1 }; send(s, (char *)l, 4, 0); send(s, m, sizeof m - 1, 0); }
            Sleep(1000);
            goto out;
        }
    }
    if (!recvn(s, b, 1)) goto out;
    for (int i = 0; i < 50 && (!g_w || (!g_fresh && i < 10)); i++) Sleep(100);
    {
        EnterCriticalSection(&g_fblock);
        c->fbgen = g_fbgen; int w = g_w, h = g_h;
        LeaveCriticalSection(&g_fblock);
        const char name[] = "moto-windows";
        uint8_t si[24] = { (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 8), (uint8_t)h,
                           32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0, 0, 0, 0, sizeof name - 1 };
        send(s, (char *)si, 24, 0); send(s, name, sizeof name - 1, 0);
    }
    c->bpp = 32; c->bigendian = 0; c->rs = 16; c->gs = 8; c->bs = 0; c->rmax = c->gmax = c->bmax = 255; c->jpegq = -1;
    EnterCriticalSection(&g_clock);
    InterlockedOr(&g_clientbits, c->bit);
    LeaveCriticalSection(&g_clock);
    lg("client %d connected", c->id);
    snd = CreateThread(NULL, 0, client_sender, c, 0, NULL);
    for (;;) {
        if (!recvn(s, b, 1)) break;
        switch (b[0]) {
        case 0:
            if (!recvn(s, b, 19)) goto out;
            if (!b[6]) { lg("client %d: colour maps aren't supported", c->id); goto out; }
            if (b[3] != 8 && b[3] != 16 && b[3] != 32) { lg("client %d: %d bpp isn't supported", c->id, b[3]); goto out; }
            c->bpp = b[3]; c->bigendian = b[5] ? 1 : 0;
            c->rmax = b[7] << 8 | b[8]; c->gmax = b[9] << 8 | b[10]; c->bmax = b[11] << 8 | b[12];
            c->rs = b[13]; c->gs = b[14]; c->bs = b[15];
            lg("client %d: %d bpp, shifts %d/%d/%d", c->id, c->bpp, c->rs, c->gs, c->bs);
            break;
        case 2: {
            if (!recvn(s, b, 3)) goto out;
            int n = b[1] << 8 | b[2];
            c->tight = c->richcursor = c->copyrect = c->desktopsize = 0; c->jpegq = -1;
            for (int i = 0; i < n; i++) {
                if (!recvn(s, b, 4)) goto out;
                int32_t e = (int32_t)((uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]);
                if (e == 7) c->tight = 1;
                else if (e == 1) c->copyrect = 1;
                else if (e == -239) c->richcursor = 1;
                else if (e == -223) c->desktopsize = 1;
                else if (e >= -32 && e <= -23) c->jpegq = e + 32;
            }
            c->curgen = 0;
            lg("client %d: tight %d, jpeg %d, cursor %d", c->id, c->tight, c->jpegq, c->richcursor);
            break;
        }
        case 3:
            if (!recvn(s, b, 9)) goto out;
            if (!b[0]) {
                c->req.left = b[1] << 8 | b[2]; c->req.top = b[3] << 8 | b[4];
                c->req.right = c->req.left + (b[5] << 8 | b[6]); c->req.bottom = c->req.top + (b[7] << 8 | b[8]);
                c->full = 1;
            }
            InterlockedExchange(&c->want, 1);
            break;
        case 4: {
            if (!recvn(s, b, 7)) goto out;
            uint32_t ks = (uint32_t)b[3] << 24 | b[4] << 16 | b[5] << 8 | b[6];
            follow_input_desktop();
            send_key(ks, b[0]);
            break;
        }
        case 5: {
            if (!recvn(s, b, 5)) goto out;
            int x = b[1] << 8 | b[2], y = b[3] << 8 | b[4];
            follow_input_desktop();
            send_mouse(b[0], x, y, c->mask);
            c->mask = b[0]; c->lastx = x; c->lasty = y;
            break;
        }
        case 6: {
            if (!recvn(s, b, 7)) goto out;
            uint32_t n = (uint32_t)b[3] << 24 | b[4] << 16 | b[5] << 8 | b[6];
            if (n > (1u << 24)) goto out;
            char *t = (char *)malloc(n + 1);
            if (!recvn(s, t, (int)n)) { free(t); goto out; }
            t[n] = 0;
            if (OpenClipboard(NULL)) {
                EmptyClipboard();
                HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (n + 1) * sizeof(WCHAR));
                WCHAR *wt = (WCHAR *)GlobalLock(g);
                for (uint32_t i = 0; i <= n; i++) wt[i] = (uint8_t)t[i];
                GlobalUnlock(g);
                SetClipboardData(CF_UNICODETEXT, g);
                CloseClipboard();
            }
            free(t);
            break;
        }
        default:
            lg("client %d: unknown message %d", c->id, b[0]);
            goto out;
        }
    }
out:
    lg("client %d gone", c->id);
    InterlockedAnd(&g_clientbits, ~(LONG)c->bit);
    closesocket(s);
    c->s = INVALID_SOCKET;
    if (snd) { WaitForSingleObject(snd, 5000); CloseHandle(snd); }
    EnterCriticalSection(&g_clock);
    g_clients[c->id] = NULL;
    LeaveCriticalSection(&g_clock);
    if (c->jpeg.f) IWICImagingFactory_Release(c->jpeg.f);
    free(c->jpeg.bgr); free(c->out); free(c);
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

static void serve(int port)
{
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    InitializeCriticalSection(&g_fblock); InitializeCriticalSection(&g_snaplock); InitializeCriticalSection(&g_clock);
    g_changed = CreateEventA(NULL, FALSE, FALSE, NULL);
    load_password();
    follow_input_desktop();
    CloseHandle(CreateThread(NULL, 0, capture_thread, NULL, 0, NULL));
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int one = 1; setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (char *)&one, sizeof one);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons((u_short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (int i = 0; bind(ls, (struct sockaddr *)&a, sizeof a); i++) {
        if (i == 30) { lg("bind port %d failed (%d)", port, WSAGetLastError()); return; }
        Sleep(1000);
    }
    listen(ls, 4);
    lg("listening on port %d", port);
    for (;;) {
        SOCKET s = accept(ls, NULL, NULL);
        if (s == INVALID_SOCKET) continue;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
        int sb = 4 << 20; setsockopt(s, SOL_SOCKET, SO_SNDBUF, (char *)&sb, sizeof sb);
        EnterCriticalSection(&g_clock);
        int id = -1;
        for (int i = 0; i < MAXCLIENTS; i++) if (!g_clients[i]) { id = i; break; }
        client_t *c = NULL;
        if (id >= 0) { c = (client_t *)calloc(1, sizeof *c); c->s = s; c->id = id; c->bit = (uint8_t)(1 << id); g_clients[id] = c; }
        LeaveCriticalSection(&g_clock);
        if (!c) { closesocket(s); continue; }
        CloseHandle(CreateThread(NULL, 0, client_thread, c, 0, NULL));
    }
}

static SERVICE_STATUS_HANDLE g_ss;
static SERVICE_STATUS g_st = { SERVICE_WIN32_OWN_PROCESS, SERVICE_START_PENDING, 0, 0, 0, 0, 0 };
static int g_port = 5910;

static HANDLE launch_in_session(DWORD sess)
{
    HANDLE me = NULL, tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &me)) return NULL;
    DuplicateTokenEx(me, MAXIMUM_ALLOWED, NULL, SecurityIdentification, TokenPrimary, &tok);
    CloseHandle(me);
    if (!tok) return NULL;
    SetTokenInformation(tok, TokenSessionId, &sess, sizeof sess);
    char exe[MAX_PATH], line[MAX_PATH + 32];
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    snprintf(line, sizeof line, "\"%s\" -s %d", exe, g_port);
    STARTUPINFOA si = { sizeof si }; PROCESS_INFORMATION pi;
    si.lpDesktop = "winsta0\\default";
    BOOL ok = CreateProcessAsUserA(tok, NULL, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(tok);
    if (!ok) { lg("launch in session %lu failed: %lu", sess, GetLastError()); return NULL; }
    CloseHandle(pi.hThread);
    lg("started in session %lu (pid %lu)", sess, pi.dwProcessId);
    return pi.hProcess;
}

static DWORD WINAPI ctl(DWORD c, DWORD t, LPVOID d, LPVOID x)
{
    (void)t; (void)d; (void)x;
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) {
        InterlockedExchange(&g_stop, 1);
        g_st.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(g_ss, &g_st);
    }
    return NO_ERROR;
}

static void WINAPI svc_main(DWORD argc, LPSTR *argv)
{
    (void)argc; (void)argv;
    g_ss = RegisterServiceCtrlHandlerExA("mwvnc", ctl, NULL);
    g_st.dwCurrentState = SERVICE_RUNNING;
    g_st.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(g_ss, &g_st);
    HANDLE child = NULL; DWORD sess = 0xFFFFFFFF;
    while (!g_stop) {
        DWORD now = WTSGetActiveConsoleSessionId();
        if (child && (now != sess || WaitForSingleObject(child, 0) == WAIT_OBJECT_0)) {
            TerminateProcess(child, 0); WaitForSingleObject(child, 3000); CloseHandle(child); child = NULL;
        }
        if (!child && now != 0xFFFFFFFF) { child = launch_in_session(now); sess = now; }
        Sleep(child ? 1000 : 3000);
    }
    if (child) { TerminateProcess(child, 0); CloseHandle(child); }
    g_st.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_ss, &g_st);
}

int main(int argc, char **argv)
{
    InitializeCriticalSection(&g_loglock);
    CreateDirectoryA("C:\\mwgpu", NULL);
    CreateDirectoryA("C:\\mwgpu\\logs", NULL);
    g_log = _fsopen("C:\\mwgpu\\logs\\mwvnc.log", "a", _SH_DENYNO);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 2) g_port = atoi(argv[2]);
    if (argc > 1 && (!strcmp(argv[1], "-c") || !strcmp(argv[1], "-s"))) {
        lg("mwvnc %s, port %d", argv[1], g_port);
        serve(g_port);
        return 0;
    }
    lg("mwvnc service start");
    SERVICE_TABLE_ENTRYA t[] = { { "mwvnc", svc_main }, { NULL, NULL } };
    if (!StartServiceCtrlDispatcherA(t)) { lg("not started as a service (%lu)", GetLastError()); return 1; }
    return 0;
}
