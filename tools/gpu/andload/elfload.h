#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct elf_module {
    char path[260];
    unsigned char *base;
    size_t size;
    const char *strtab;
    const void *symtab;
    const uint32_t *hash;
    const uint32_t *gnuhash;
    int missing;
} elf_module;

typedef void *(*elf_resolver)(const char *name);

elf_module *elf_load(const char *path, elf_resolver host, int run_init);
void *elf_sym(elf_module *m, const char *name);
const char *elf_where(uintptr_t addr, uintptr_t *off);

void *os_reserve(size_t size);
void os_protect_exec(void *p, size_t size);
void *os_missing_stub(const char *name);
void os_thread_init(void);
int64_t os_tls_alloc(size_t size, size_t align);
void *os_tlsdesc_resolver(void);
