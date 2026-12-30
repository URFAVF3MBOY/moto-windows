/* SPDX-License-Identifier: MIT */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11_1.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#define T(x) do { hr = (x); printf("%08lx %s\n", hr, #x); if (FAILED(hr)) return 1; } while (0)

int wmain(int c, WCHAR **v)
{
    HRESULT hr; ID3D11Device *dev; ID3D11DeviceContext *ctx; D3D_FEATURE_LEVEL fl; UINT token; ID3D10Multithread *mt;
    IMFDXGIDeviceManager *man; IMFAttributes *at; IMFSourceReader *r; IMFMediaType *mt1;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (c < 2) return 1;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    T(MFStartup(MF_VERSION, 0));
    T(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx));
    printf("level %x\n", fl);
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_ID3D10Multithread, (void **)&mt))) ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
    T(MFCreateDXGIDeviceManager(&token, &man));
    T(IMFDXGIDeviceManager_ResetDevice(man, (IUnknown *)dev, token));
    T(MFCreateAttributes(&at, 3));
    IMFAttributes_SetUnknown(at, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)man);
    IMFAttributes_SetUINT32(at, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    T(MFCreateSourceReaderFromURL(v[1], at, &r));
    T(MFCreateMediaType(&mt1));
    IMFMediaType_SetGUID(mt1, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(mt1, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    T(IMFSourceReader_SetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, mt1));
    LARGE_INTEGER q, t0, t1; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&t0);
    unsigned n = 0, gpu = 0;
    while (n < 300) {
        DWORD i, f = 0; LONGLONG ts; IMFSample *s = NULL; IMFMediaBuffer *b; IMFDXGIBuffer *d;
        hr = IMFSourceReader_ReadSample(r, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &i, &f, &ts, &s);
        if (FAILED(hr) || (f & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR))) { printf("end %08lx flags %lx\n", hr, f); break; }
        if (!s) continue;
        if (SUCCEEDED(IMFSample_GetBufferByIndex(s, 0, &b))) {
            if (SUCCEEDED(IMFMediaBuffer_QueryInterface(b, &IID_IMFDXGIBuffer, (void **)&d))) {
                ID3D11Texture2D *t; UINT sub = 0;
                if (!gpu++ && SUCCEEDED(IMFDXGIBuffer_GetResource(d, &IID_ID3D11Texture2D, (void **)&t))) {
                    D3D11_TEXTURE2D_DESC td; ID3D11Texture2D_GetDesc(t, &td); IMFDXGIBuffer_GetSubresourceIndex(d, &sub);
                    printf("texture %ux%u x%u format %u bind %x misc %x, slice %u\n", td.Width, td.Height, td.ArraySize, td.Format, td.BindFlags, td.MiscFlags, sub);
                    ID3D11Texture2D_Release(t);
                }
                IMFDXGIBuffer_Release(d);
            }
            IMFMediaBuffer_Release(b);
        }
        IMFSample_Release(s); n++;
    }
    QueryPerformanceCounter(&t1);
    printf("%u pictures, %u on the GPU, %.2f ms each\n", n, gpu, n ? (t1.QuadPart - t0.QuadPart) * 1e3 / q.QuadPart / n : 0);
    return 0;
}
