#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "elfload.h"
#include "srvemu.h"
#include "andl_dev.h"

typedef void *(*PFN_gipa)(void *instance, const char *name);
extern FILE *andl_log_file;
void *host_resolve(const char *name);

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static PFN_gipa g_gipa;
static char g_dir[MAX_PATH];

static void dll_dir(char *out, size_t n)
{
    HMODULE self = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)dll_dir, &self);
    GetModuleFileNameA(self, out, (DWORD)n);
    char *s = strrchr(out, '\\');
    if (s) *s = 0;
}

static BOOL CALLBACK init(PINIT_ONCE o, void *p, void **c)
{
    (void)o; (void)p; (void)c;
    char base[MAX_PATH], path[MAX_PATH];
    dll_dir(base, sizeof(base));
    const char *d = getenv("PVR_VK_DIR");
    snprintf(g_dir, sizeof(g_dir), "%s", d ? d : base);
    if (!d) strncat(g_dir, "\\pvr", sizeof(g_dir) - strlen(g_dir) - 1);
    if (!d && GetFileAttributesA(g_dir) == INVALID_FILE_ATTRIBUTES) {
        GetSystemDirectoryA(path, sizeof(path));
        snprintf(g_dir, sizeof(g_dir), "%s\\pvr", path);
    }
    const char *lg = getenv("PVR_VK_LOG");
    char exe[MAX_PATH] = "", *en;
    GetModuleFileNameA(NULL, exe, sizeof(exe));
    en = strrchr(exe, '\\') ? strrchr(exe, '\\') + 1 : exe;
    if (strrchr(en, '.')) *strrchr(en, '.') = 0;
    if (GetFileAttributesA("C:\\mwgpu\\logs") != INVALID_FILE_ATTRIBUTES)
        snprintf(path, sizeof(path), "C:\\mwgpu\\logs\\pvr_vk-%s-%lu.log", en, GetCurrentProcessId());
    else {
        char tmpdir[MAX_PATH] = "";
        GetTempPathA(sizeof(tmpdir), tmpdir);
        snprintf(path, sizeof(path), "%spvr_vk.log", tmpdir);
    }
    if (freopen(lg ? lg : path, "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
    fprintf(stderr, "pvr_vk: loaded into %s (pid %lu)\n", exe, GetCurrentProcessId());
    andl_log_file = stderr;
    os_thread_init();
    snprintf(path, sizeof(path), "%s\\fill.bin", g_dir);
    if (!srvemu_init(path, getenv("SRVEMU_FAKE") ? &srvemu_fake : &srvemu_kmt)) { fprintf(stderr, "pvr_vk: no bridge emulation\n"); return TRUE; }
    andl_dev.open = srvemu_open; andl_dev.close = srvemu_close; andl_dev.ioctl = srvemu_ioctl;
    andl_dev.mmap = srvemu_mmap; andl_dev.munmap = srvemu_munmap;
    andl_dev.sync_wait = srvemu_sync_wait; andl_dev.sync_merge = srvemu_sync_merge; andl_dev.dup = srvemu_dup;
    static const char *libs[] = { "libc++.so", "libsrv_um.so", "libusc.so", "libufwriter.so", "vulkan.mtk.so" };
    elf_module *m = NULL;
    for (int i = 0; i < 5; i++) {
        snprintf(path, sizeof(path), "%s\\%s", g_dir, libs[i]);
        m = elf_load(path, host_resolve, 1);
        if (!m) { fprintf(stderr, "pvr_vk: loading %s failed\n", path); return TRUE; }
    }
    unsigned char *hmi = elf_sym(m, "HMI");
    if (!hmi) { fprintf(stderr, "pvr_vk: no HMI\n"); return TRUE; }
    int (**methods)(void *, const char *, void **) = *(void **)(hmi + 32);
    void *dev = NULL;
    if (methods[0](hmi, "vk0", &dev) || !dev) { fprintf(stderr, "pvr_vk: HAL open failed\n"); return TRUE; }
    g_gipa = *(PFN_gipa *)((unsigned char *)dev + 136);
    fprintf(stderr, "pvr_vk: driver ready (vkGetInstanceProcAddr %p)\n", (void *)g_gipa);
    return TRUE;
}

static PFN_gipa gipa(void)
{
    InitOnceExecuteOnce(&g_once, init, NULL, NULL);
    os_thread_init();
    return g_gipa;
}

__declspec(dllexport) int vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version)
{
    if (*version > 5) *version = 5;
    return 0;
}

void *wsi_get_instance_proc(void *driver_gipa, void *instance, const char *name);

#ifdef _M_ARM64EC
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "x64calls.h"
void *x64_callable(const char *name, void *f)
{
    MEMORY_BASIC_INFORMATION m;
    if (!f || (VirtualQuery(f, &m, sizeof(m)) && m.Type == MEM_IMAGE)) return f;
    for (int lo = 0, hi = (int)(sizeof(x64calls) / sizeof(x64calls[0])) - 1; lo <= hi; ) {
        int i = (lo + hi) / 2, c = strcmp(name, x64calls[i].name);
        if (!c) { *x64calls[i].real = f; return x64calls[i].ours; }
        if (c < 0) hi = i - 1; else lo = i + 1;
    }
    fprintf(stderr, "pvr_vk: %s: x64 programs can't call it\n", name);
    return f;
}
#else
void *x64_callable(const char *name, void *f) { (void)name; return f; }
#endif

__declspec(dllexport) void *vk_icdGetInstanceProcAddr(void *instance, const char *name)
{
    PFN_gipa g = gipa();
    if (!g) return NULL;
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (void *)vk_icdGetInstanceProcAddr;
    return x64_callable(name, wsi_get_instance_proc((void *)g, instance, name));
}

__declspec(dllexport) void *vk_icdGetPhysicalDeviceProcAddr(void *instance, const char *name)
{
    PFN_gipa g = gipa();
    return g ? x64_callable(name, wsi_get_instance_proc((void *)g, instance, name)) : NULL;
}

__declspec(dllexport) void *vkGetInstanceProcAddr(void *instance, const char *name) { return vk_icdGetInstanceProcAddr(instance, name); }

__declspec(dllexport) void *vkGetDeviceProcAddr(void *device, const char *name)
{
    typedef void *(*gdpa_t)(void *, const char *);
    PFN_gipa g = gipa();
    gdpa_t f = g ? (gdpa_t)wsi_get_instance_proc((void *)g, NULL, "vkGetDeviceProcAddr") : NULL;
    return f ? f(device, name) : NULL;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    (void)r;
    if (reason == DLL_PROCESS_ATTACH) {
        HMODULE self;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)h, &self);
    }
    if (reason == DLL_PROCESS_ATTACH || reason == DLL_THREAD_ATTACH) os_thread_init();
    return TRUE;
}

__declspec(dllexport) int pvr_vk_import_kmt(uint32_t allocation, uint32_t paging_queue, volatile uint64_t *paging_fence,
                                            void *cpu, uint64_t size)
{
    if (!gipa()) return -1;
    return srvemu_import_fd(allocation, paging_queue, paging_fence, cpu, size, 0);
}
