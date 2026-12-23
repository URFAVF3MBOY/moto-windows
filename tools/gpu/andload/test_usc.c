#include <stdio.h>
#include <string.h>
#include "elfload.h"

void *host_resolve(const char *name);
#ifdef _WIN32
int tpidr_test(void);
#endif

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "libusc.so";
#ifdef _WIN32
    tpidr_test();
#endif
    os_thread_init();
    elf_module *m = elf_load(path, host_resolve, 1);
    if (!m) { printf("load failed\n"); return 1; }
    printf("loaded %s at %p (%zu bytes), %d unresolved imports\n", path, (void *)m->base, m->size, m->missing);
    const char *(*errstr)(int) = (const char *(*)(int))elf_sym(m, "PVRUniFlexGetErrorString");
    printf("PVRUniFlexGetErrorString at %p\n", (void *)errstr);
    for (int i = 0; errstr && i < 6; i++) {
        const char *s = errstr(i);
        printf("  error %d: %s\n", i, s ? s : "(null)");
    }
    return 0;
}
