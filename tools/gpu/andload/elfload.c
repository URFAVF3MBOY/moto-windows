#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "elfload.h"

#define PT_LOAD 1
#define PT_DYNAMIC 2
#define DT_NULL 0
#define DT_NEEDED 1
#define DT_PLTRELSZ 2
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_INIT 12
#define DT_JMPREL 23
#define DT_INIT_ARRAY 25
#define DT_INIT_ARRAYSZ 27
#define DT_GNU_HASH 0x6ffffef5
#define R_AARCH64_ABS64 257
#define R_AARCH64_GLOB_DAT 1025
#define R_AARCH64_JUMP_SLOT 1026
#define R_AARCH64_RELATIVE 1027
#define R_AARCH64_TLSDESC 1031
#define PT_TLS 7

typedef struct { unsigned char ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff;
                 uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } Ehdr;
typedef struct { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; } Phdr;
typedef struct { int64_t tag; uint64_t val; } Dyn;
typedef struct { uint32_t name; unsigned char info, other; uint16_t shndx; uint64_t value, size; } Sym;
typedef struct { uint64_t offset, info; int64_t addend; } Rela;

static elf_module *g_mods[32];
static int g_nmods;

static void *module_sym(elf_module *m, const char *name)
{
    const Sym *st = m->symtab;
    if (m->gnuhash) {
        const uint32_t *g = m->gnuhash;
        uint32_t nb = g[0], symoff = g[1], bloom = g[2];
        const uint32_t *buckets = g + 4 + bloom * 2, *chain = buckets + nb;
        uint32_t hv = 5381;
        for (const unsigned char *p = (const unsigned char *)name; *p; p++) hv = hv * 33 + *p;
        uint32_t i = buckets[hv % nb];
        if (i < symoff) return NULL;
        for (;; i++) {
            uint32_t h2 = chain[i - symoff];
            if ((hv | 1) == (h2 | 1) && st[i].shndx && !strcmp(m->strtab + st[i].name, name))
                return m->base + st[i].value;
            if (h2 & 1) return NULL;
        }
    }
    const uint32_t *h = m->hash;
    if (!h) return NULL;
    uint32_t nb = h[0], hv = 0, g;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        hv = (hv << 4) + *p;
        if ((g = hv & 0xf0000000u)) hv ^= g >> 24;
        hv &= ~g;
    }
    for (uint32_t i = h[2 + hv % nb]; i; i = h[2 + nb + i])
        if (st[i].shndx && st[i].value && !strcmp(m->strtab + st[i].name, name))
            return m->base + st[i].value;
    return NULL;
}

void *elf_sym(elf_module *m, const char *name) { return module_sym(m, name); }

const char *elf_where(uintptr_t a, uintptr_t *off)
{
    for (int i = 0; i < g_nmods; i++)
        if (a >= (uintptr_t)g_mods[i]->base && a < (uintptr_t)g_mods[i]->base + g_mods[i]->size) {
            *off = a - (uintptr_t)g_mods[i]->base;
            const char *n = strrchr(g_mods[i]->path, '/');
            if (!n) n = strrchr(g_mods[i]->path, '\\');
            return n ? n + 1 : g_mods[i]->path;
        }
    return NULL;
}

static void *resolve(const char *name, elf_resolver host)
{
    for (int i = 0; i < g_nmods; i++) {
        void *p = module_sym(g_mods[i], name);
        if (p) return p;
    }
    return host ? host(name) : NULL;
}

elf_module *elf_load(const char *path, elf_resolver host, int run_init)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "elfload: cannot open %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *file = malloc(fsz);
    if (!file || fread(file, 1, fsz, f) != (size_t)fsz) { fclose(f); free(file); return NULL; }
    fclose(f);
    Ehdr *eh = (Ehdr *)file;
    if (memcmp(eh->ident, "\177ELF", 4) || eh->ident[4] != 2 || eh->machine != 183) {
        fprintf(stderr, "elfload: %s is not an ELF64 AArch64 file\n", path);
        free(file);
        return NULL;
    }
    Phdr *ph = (Phdr *)(file + eh->phoff);
    uint64_t lo = ~0ull, hi = 0;
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_LOAD) {
            if (ph[i].vaddr < lo) lo = ph[i].vaddr & ~0xfffull;
            if (ph[i].vaddr + ph[i].memsz > hi) hi = ph[i].vaddr + ph[i].memsz;
        }
    size_t span = (size_t)((hi - lo + 0xffff) & ~0xffffull);
    unsigned char *base = os_reserve(span);
    if (!base) { free(file); return NULL; }
    base -= lo;
    Dyn *dyn = NULL;
    int64_t tls_off = -1;
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_TLS) {
            tls_off = os_tls_alloc((size_t)ph[i].memsz, (size_t)ph[i].align);
            if (ph[i].filesz) fprintf(stderr, "elfload: %s: TLS init image not supported (zeroed)\n", path);
        }
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type == PT_LOAD) memcpy(base + ph[i].vaddr, file + ph[i].offset, ph[i].filesz);
        if (ph[i].type == PT_DYNAMIC) dyn = (Dyn *)(base + ph[i].vaddr);
    }
    elf_module *m = calloc(1, sizeof(*m));
    snprintf(m->path, sizeof(m->path), "%s", path);
    m->base = base;
    m->size = span;
    Rela *rela = NULL, *jmprel = NULL;
    uint64_t relasz = 0, pltsz = 0, initarr = 0, initarrsz = 0, init = 0;
    for (Dyn *d = dyn; d && d->tag != DT_NULL; d++)
        switch (d->tag) {
        case DT_STRTAB: m->strtab = (const char *)(base + d->val); break;
        case DT_SYMTAB: m->symtab = base + d->val; break;
        case DT_HASH: m->hash = (const uint32_t *)(base + d->val); break;
        case DT_GNU_HASH: m->gnuhash = (const uint32_t *)(base + d->val); break;
        case DT_RELA: rela = (Rela *)(base + d->val); break;
        case DT_RELASZ: relasz = d->val; break;
        case DT_JMPREL: jmprel = (Rela *)(base + d->val); break;
        case DT_PLTRELSZ: pltsz = d->val; break;
        case DT_INIT_ARRAY: initarr = d->val; break;
        case DT_INIT_ARRAYSZ: initarrsz = d->val; break;
        case DT_INIT: init = d->val; break;
        }
    const Sym *st = m->symtab;
    int missing = 0;
    for (int pass = 0; pass < 2; pass++) {
        Rela *r = pass ? jmprel : rela;
        uint64_t n = (pass ? pltsz : relasz) / sizeof(Rela);
        for (uint64_t i = 0; r && i < n; i++) {
            uint32_t type = (uint32_t)r[i].info, si = (uint32_t)(r[i].info >> 32);
            uint64_t *where = (uint64_t *)(base + r[i].offset);
            if (type == R_AARCH64_RELATIVE) { *where = (uint64_t)(base + r[i].addend); continue; }
            if (type == R_AARCH64_TLSDESC) {
                if (tls_off < 0 || (si && !st[si].shndx)) fprintf(stderr, "elfload: %s: TLSDESC not supported here\n", path);
                where[0] = (uint64_t)os_tlsdesc_resolver();
                where[1] = (uint64_t)(tls_off + (si ? (int64_t)st[si].value : 0) + r[i].addend);
                continue;
            }
            void *s = NULL;
            const char *name = m->strtab + st[si].name;
            if (st[si].shndx) s = base + st[si].value;
            else s = resolve(name, host);
            if (!s) {
                if (missing++ < 40) fprintf(stderr, "elfload: %s: unresolved %s\n", path, name);
                s = (void *)os_missing_stub(name);
            }
            if (type == R_AARCH64_ABS64 || type == R_AARCH64_GLOB_DAT) *where = (uint64_t)s + r[i].addend;
            else if (type == R_AARCH64_JUMP_SLOT) *where = (uint64_t)s;
            else fprintf(stderr, "elfload: %s: relocation type %u not handled\n", path, type);
        }
    }
    m->missing = missing;
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_LOAD && (ph[i].flags & 1))
            os_protect_exec(base + (ph[i].vaddr & ~0xfffull), (size_t)(ph[i].vaddr + ph[i].filesz - (ph[i].vaddr & ~0xfffull)));
    free(file);
    if (g_nmods < 32) g_mods[g_nmods++] = m;
    if (run_init) {
        if (init) ((void (*)(void))(base + init))();
        for (uint64_t i = 0; i < initarrsz / 8; i++) {
            uint64_t fn = ((uint64_t *)(base + initarr))[i];
            if (fn && fn != ~0ull) ((void (*)(void))fn)();
        }
    }
    return m;
}
