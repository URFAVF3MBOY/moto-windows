#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "elfload.h"
#ifdef _WIN32
#include <stdlib.h>
#include "srvemu.h"
#include "andl_dev.h"
#endif

void *host_resolve(const char *name);
extern void *(*vkfill_icd_sym)(const char *name);
int vkfill_main(int argc, char **argv);
int vkcopy_main(void);
int vktri_main(int argc, char **argv);
static elf_module *g_icd;
static void *g_gipa;
static void *icd_sym(const char *name)
{
    if (!strcmp(name, "vk_icdGetInstanceProcAddr")) return g_gipa;
    return elf_sym(g_icd, name);
}
static int open_hal(void)
{
    unsigned char *hmi = elf_sym(g_icd, "HMI");
    if (!hmi) { printf("andload: no HMI\n"); return 0; }
    printf("andload: HAL module id \"%s\" name \"%s\"\n", *(char **)(hmi + 8), *(char **)(hmi + 16));
    int (**methods)(void *, const char *, void **) = *(void **)(hmi + 32);
    void *dev = NULL;
    int r = methods[0](hmi, "vk0", &dev);
    if (r || !dev) { printf("andload: HAL open -> %d\n", r); return 0; }
    g_gipa = *(void **)((unsigned char *)dev + 136);
    printf("andload: hwvulkan device %p, GetInstanceProcAddr %p\n", dev, g_gipa);
    return g_gipa != NULL;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
#ifdef _WIN32
    static const char *libs[] = { "libc++.so", "libsrv_um.so", "libusc.so", "libufwriter.so", "vulkan.mtk.so" };
#else
    static const char *libs[] = { "libsrv_um.so", "libusc.so", "libufwriter.so", "vulkan.mtk.so" };
#endif
    const int nlibs = sizeof(libs) / sizeof(libs[0]);
    char path[512];
    os_thread_init();
#ifdef _WIN32
    snprintf(path, sizeof(path), "%s/fill.bin", dir);
    if (srvemu_init(path, getenv("SRVEMU_FAKE") ? &srvemu_fake : &srvemu_kmt)) {
        andl_dev.open = srvemu_open; andl_dev.close = srvemu_close; andl_dev.ioctl = srvemu_ioctl;
        andl_dev.mmap = srvemu_mmap; andl_dev.munmap = srvemu_munmap;
        andl_dev.sync_wait = srvemu_sync_wait; andl_dev.sync_merge = srvemu_sync_merge; andl_dev.dup = srvemu_dup;
    }
#endif
    for (int i = 0; i < nlibs; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, libs[i]);
        elf_module *m = elf_load(path, host_resolve, 1);
        if (!m) { printf("andload: %s failed\n", path); return 1; }
        printf("andload: %s at %p, %d unresolved\n", libs[i], (void *)m->base, m->missing);
        g_icd = m;
    }
    if (!open_hal()) return 1;
    vkfill_icd_sym = icd_sym;
    char gipa[64];
    snprintf(gipa, sizeof(gipa), "ANDLOAD_GIPA=%llx", (unsigned long long)(uintptr_t)g_gipa);
#ifdef _WIN32
    _putenv(gipa);
#else
    putenv(strdup(gipa));
#endif
    const char *prog = argc > 2 ? argv[2] : "fill";
    if (!strcmp(prog, "copy")) return vkcopy_main();
    if (!strcmp(prog, "tri")) { char *av[] = { "vktri", argc > 3 ? argv[3] : "1", NULL }; return vktri_main(2, av); }
    char *av[] = { "vkfill", argc > 3 ? argv[3] : "fill.spv", NULL };
    return vkfill_main(2, av);
}
