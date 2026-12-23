#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SS 4096u

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static int die(const char *m) { fprintf(stderr, "gptshrink: %s\n", m); exit(1); }

typedef struct { uint64_t cur, alt, elba; uint32_t n, esz, hs; } Hdr;

static Hdr check(const uint8_t *h, const uint8_t *e, const char *name)
{
    Hdr r;
    uint8_t tmp[512];
    if (memcmp(h, "EFI PART", 8) != 0) die("no GPT header");
    r.hs = rd32(h + 12); r.cur = rd64(h + 24); r.alt = rd64(h + 32);
    r.elba = rd64(h + 72); r.n = rd32(h + 80); r.esz = rd32(h + 84);
    if (r.hs < 92 || r.hs > sizeof(tmp) || r.esz != 128 || r.n == 0 || r.n * r.esz > 4 * SS) die("unexpected GPT layout");
    memcpy(tmp, h, r.hs); wr32(tmp + 16, 0);
    int okh = crc32(tmp, r.hs) == rd32(h + 16);
    int oke = e ? crc32(e, r.n * r.esz) == rd32(h + 88) : 1;
    if (e) printf("%s: header at %llu, entries at %llu, %u entries, CRCs %s\n", name, (unsigned long long)r.cur,
           (unsigned long long)r.elba, r.n, okh && oke ? "ok" : "BAD");
    if (!okh || !oke) die("GPT CRC mismatch - not touching it");
    return r;
}

static int find(const uint8_t *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *x = e + i * 128 + 56;
        size_t k = 0;
        while (name[k] && x[2 * k] == (uint8_t)name[k] && x[2 * k + 1] == 0) k++;
        if (!name[k] && x[2 * k] == 0 && x[2 * k + 1] == 0) return (int)i;
    }
    return -1;
}

static void fix(uint8_t *h, const uint8_t *e, const Hdr *r)
{
    wr32(h + 88, crc32(e, r->n * r->esz));
    wr32(h + 16, 0);
    wr32(h + 16, crc32(h, r->hs));
}

static void save(const char *dir, const char *name, const uint8_t *b, size_t n)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", dir, name);
    FILE *f = fopen(p, "wb");
    if (!f || fwrite(b, 1, n, f) != n || fflush(f) || fsync(fileno(f)) || fclose(f)) die("could not save the GPT backup");
    printf("saved %s\n", p);
}

int main(int argc, char **argv)
{
    if (argc != 3 && !(argc == 5 && !strcmp(argv[3], "--apply")))
        die("usage: gptshrink <disk> <android_gib> [--apply <backup_dir>]");
    int apply = argc == 5;
    long gib = strtol(argv[2], NULL, 10);
    if (gib < 8) die("android_gib must be at least 8");

    int fd = open(argv[1], (apply ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (fd < 0) { perror(argv[1]); return 1; }
    int ss = 0;
    if (ioctl(fd, BLKSSZGET, &ss) || ss != (int)SS) die("expected 4096-byte sectors");

    static uint8_t head[8 * SS], tail[8 * SS], ohead[8 * SS], otail[8 * SS];
    if (pread(fd, head, sizeof(head), 0) != (ssize_t)sizeof(head)) die("read failed");
    Hdr p = check(head + SS, NULL, "primary");
    if (p.cur != 1 || p.elba != 2) die("primary GPT not at LBA 1/2");
    check(head + SS, head + 2 * SS, "primary");
    uint64_t tl = p.alt - 7;
    if (pread(fd, tail, sizeof(tail), (off_t)(tl * SS)) != (ssize_t)sizeof(tail)) die("read failed (backup)");
    Hdr b = check(tail + 7 * SS, NULL, "backup ");
    if (b.cur != p.alt || b.alt != 1 || b.elba < tl || b.elba + 4 > p.alt) die("backup GPT not where the primary says");
    uint8_t *be = tail + (b.elba - tl) * SS;
    check(tail + 7 * SS, be, "backup ");
    memcpy(ohead, head, sizeof(head)); memcpy(otail, tail, sizeof(tail));

    uint8_t *pe = head + 2 * SS;
    int ip = find(pe, p.n, "userdata"), ib = find(be, b.n, "userdata"), fi = find(pe, p.n, "flashinfo");
    if (ip < 0 || ip != ib || fi < 0) die("userdata/flashinfo entries not found or not matching");
    if (memcmp(pe + ip * 128, be + ib * 128, 128) != 0) die("primary and backup userdata entries differ");
    uint64_t start = rd64(pe + ip * 128 + 32), end = rd64(pe + ip * 128 + 40), fis = rd64(pe + fi * 128 + 32);
    uint64_t nend = start + (uint64_t)gib * 262144 - 1;
    printf("userdata: %llu-%llu (%.1f GiB) -> %llu-%llu (%ld GiB)\n", (unsigned long long)start, (unsigned long long)end,
           (end - start + 1) / 262144.0, (unsigned long long)start, (unsigned long long)nend, gib);
    if (nend >= end) die("can only shrink userdata");
    if (fis <= nend) die("flashinfo is not after userdata");
    printf("Windows area: %llu-%llu (%.2f GiB)\n", (unsigned long long)(nend + 1), (unsigned long long)(fis - 1),
           (fis - 1 - nend) / 262144.0);

    wr64(pe + ip * 128 + 40, nend);
    wr64(be + ib * 128 + 40, nend);
    fix(head + SS, pe, &p);
    fix(tail + 7 * SS, be, &b);
    check(head + SS, pe, "new primary");
    check(tail + 7 * SS, be, "new backup ");
    for (size_t i = 6 * SS; i < sizeof(head); i++) if (head[i] != ohead[i]) die("internal: footer changed");
    if (!apply) { printf("check OK - nothing written\n"); return 0; }

    save(argv[4], "gpt-head.bin", ohead, sizeof(ohead));
    save(argv[4], "gpt-tail.bin", otail, sizeof(otail));
    if (pwrite(fd, head + SS, 5 * SS, SS) != (ssize_t)(5 * SS)) die("write failed (primary) - restore the backup files!");
    if (pwrite(fd, tail, sizeof(tail), (off_t)(tl * SS)) != (ssize_t)sizeof(tail)) die("write failed (backup)");
    if (fsync(fd)) die("fsync failed");
    uint8_t chk[8 * SS];
    if (pread(fd, chk, sizeof(chk), 0) != (ssize_t)sizeof(chk) || memcmp(chk, head, sizeof(chk))) die("primary read-back mismatch");
    if (pread(fd, chk, sizeof(chk), (off_t)(tl * SS)) != (ssize_t)sizeof(chk) || memcmp(chk, tail, sizeof(chk))) die("backup read-back mismatch");
    printf("written and read back. Reboot for the new size to take effect.\n");
    return 0;
}
