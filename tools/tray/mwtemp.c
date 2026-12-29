/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <winternl.h>
#include <shellapi.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/MwGpuKmd/MwUapi.h"
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

static D3DKMT_HANDLE g_adapter;
static NOTIFYICONDATAW g_icon;
static UINT g_taskbar;
static int g_shown = -1000, g_added;

static int ask(D3DKMT_HANDLE h, MW_ESC_CLOCKCTL *e)
{
    D3DKMT_ESCAPE x = { 0 };
    memset(e, 0, sizeof(*e));
    e->Hdr.Magic = MW_ESCAPE_MAGIC; e->Hdr.Op = MW_ESC_CLOCK; e->Hdr.Status = -1;
    x.hAdapter = h;
    x.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    x.pPrivateDriverData = e;
    x.PrivateDriverDataSize = sizeof(*e);
    return D3DKMTEscape(&x) >= 0 && e->Hdr.Status == 0;
}

static int read_gpu(MW_ESC_CLOCKCTL *e)
{
    if (g_adapter && ask(g_adapter, e)) return 1;
    g_adapter = 0;
    D3DKMT_ENUMADAPTERS2 ea = { 0 };
    if (D3DKMTEnumAdapters2(&ea) < 0 || !ea.NumAdapters) return 0;
    ea.pAdapters = (D3DKMT_ADAPTERINFO *)calloc(ea.NumAdapters, sizeof(D3DKMT_ADAPTERINFO));
    if (ea.pAdapters && D3DKMTEnumAdapters2(&ea) >= 0)
        for (ULONG i = 0; i < ea.NumAdapters; i++) {
            D3DKMT_CLOSEADAPTER c = { ea.pAdapters[i].hAdapter };
            if (!g_adapter && ask(c.hAdapter, e)) g_adapter = c.hAdapter;
            else D3DKMTCloseAdapter(&c);
        }
    free(ea.pAdapters);
    return g_adapter != 0;
}

static HICON number(int t)
{
    const int n = GetSystemMetrics(SM_CXSMICON) * 2;
    DWORD light = 0, len = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme",
                 RRF_RT_REG_DWORD, NULL, &light, &len);
    const COLORREF col = t >= 80 ? RGB(255, 70, 60) : t >= 70 ? RGB(255, 170, 40) : light ? RGB(20, 20, 20) : RGB(255, 255, 255);
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), n, -n, 1, 32, BI_RGB } };
    DWORD *px = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0), mask = CreateBitmap(n, n, 1, 1, NULL);
    HICON ic = NULL;
    if (dc && bm && mask) {
        wchar_t s[8];
        RECT r = { 0, 0, n, n };
        HFONT f = CreateFontW(-n * 9 / 10, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        HGDIOBJ ob = SelectObject(dc, bm), of = SelectObject(dc, f);
        swprintf(s, 8, L"%d", t);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, s, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
        GdiFlush();
        for (int i = 0; i < n * n; i++) {
            const DWORD a = px[i] & 0xff;
            px[i] = a << 24 | GetRValue(col) * a / 255 << 16 | GetGValue(col) * a / 255 << 8 | GetBValue(col) * a / 255;
        }
        SelectObject(dc, ob); SelectObject(dc, of);
        DeleteObject(f);
        ICONINFO ii = { TRUE, 0, 0, mask, bm };
        ic = CreateIconIndirect(&ii);
    }
    if (bm) DeleteObject(bm);
    if (mask) DeleteObject(mask);
    if (dc) DeleteDC(dc);
    return ic;
}

static int promote(void)
{
    HKEY all, k;
    wchar_t name[64], path[MAX_PATH];
    int found = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &all)) return 0;
    for (DWORD i = 0, n = 64; !RegEnumKeyExW(all, i, name, &n, NULL, NULL, NULL, NULL); i++, n = 64) {
        DWORD len = sizeof(path), one = 1;
        if (RegGetValueW(all, name, L"ExecutablePath", RRF_RT_REG_SZ, NULL, path, &len)) continue;
        const size_t c = wcslen(path);
        if (c < 11 || _wcsicmp(path + c - 11, L"\\mwtemp.exe")) continue;
        found = 1;
        if (RegGetValueW(all, name, L"IsPromoted", RRF_RT_REG_DWORD, NULL, NULL, NULL) != ERROR_FILE_NOT_FOUND) continue;
        if (RegOpenKeyExW(all, name, 0, KEY_SET_VALUE, &k)) continue;
        RegSetValueExW(k, L"IsPromoted", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegCloseKey(k);
    }
    RegCloseKey(all);
    return found;
}

static void update(HWND w)
{
    MW_ESC_CLOCKCTL e;
    if (!read_gpu(&e)) return;
    const int t = ((int)e.TempDeci + 5) / 10;
    swprintf(g_icon.szTip, 64, L"GPU %d \u00B0C, %u MHz, %u%% busy", t, e.Mhz, e.BusyPercent);
    HICON was = g_icon.hIcon;
    const int redraw = t != g_shown || !g_added;
    if (redraw) g_icon.hIcon = number(t);
    g_icon.hWnd = w;
    if (!g_added) g_added = Shell_NotifyIconW(NIM_ADD, &g_icon);
    else if (!Shell_NotifyIconW(NIM_MODIFY, &g_icon)) g_added = 0;
    if (redraw && was) DestroyIcon(was);
    g_shown = t;
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b)
{
    if (m == g_taskbar && m) { g_added = 0; update(w); return 0; }
    switch (m) {
    case WM_TIMER: {
        static int promoted, tries;
        update(w);
        if (g_added && !promoted && tries++ < 20) promoted = promote();
        return 0;
    }
    case WM_SETTINGCHANGE: g_shown = -1000; return 0;
    case WM_APP:
        if (LOWORD(b) == WM_RBUTTONUP) {
            POINT p;
            HMENU h = CreatePopupMenu();
            GetCursorPos(&p);
            AppendMenuW(h, MF_STRING, 1, L"Close");
            SetForegroundWindow(w);
            if (TrackPopupMenu(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, w, NULL) == 1) DestroyWindow(w);
            DestroyMenu(h);
        }
        return 0;
    case WM_DESTROY: Shell_NotifyIconW(NIM_DELETE, &g_icon); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev; (void)cmd; (void)show;
    CreateMutexW(NULL, FALSE, L"Local\\MwTemp");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW c = { 0 };
    c.lpfnWndProc = proc; c.hInstance = inst; c.lpszClassName = L"MwTemp";
    RegisterClassW(&c);
    HWND w = CreateWindowW(L"MwTemp", L"MwTemp", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    g_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    g_icon.cbSize = sizeof(g_icon); g_icon.uID = 1; g_icon.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE; g_icon.uCallbackMessage = WM_APP;
    update(w);
    SetTimer(w, 1, 3000, NULL);
    for (MSG m; GetMessageW(&m, NULL, 0, 0) > 0;) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
