#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHUNK (64u << 20)

static volatile uint64_t *map_phys(int fd, uint64_t pa, size_t len) {
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)pa);
    if (p == MAP_FAILED) { perror("mmap /dev/mem"); exit(1); }
    return (volatile uint64_t *)p;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: physcopy write|verify <file> <pa> | read <pa> <len> <file>\n");
        return 2;
    }
    int mem = open("/dev/mem", O_RDWR | O_SYNC);
    if (mem < 0) { perror("/dev/mem"); return 1; }

    const char *mode = argv[1];
    if (!strcmp(mode, "write") || !strcmp(mode, "verify")) {
        uint64_t pa = strtoull(argv[3], NULL, 16);
        int fd = open(argv[2], O_RDONLY);
        if (fd < 0) { perror(argv[2]); return 1; }
        struct stat st; fstat(fd, &st);
        uint64_t total = ((uint64_t)st.st_size + 7) & ~7ull, done = 0, bad = 0;
        uint64_t *buf = malloc(CHUNK);
        if ((pa & 0xfff) || !buf) { fprintf(stderr, "pa must be 4K aligned\n"); return 1; }
        while (done < total) {
            size_t n = (total - done) > CHUNK ? CHUNK : (size_t)(total - done);
            memset(buf, 0, n);
            if (read(fd, buf, n) < 0) { perror("read"); return 1; }
            volatile uint64_t *m = map_phys(mem, pa + done, n);
            for (size_t i = 0; i < n / 8; i++) {
                if (mode[0] == 'w') m[i] = buf[i];
                else if (m[i] != buf[i]) bad++;
            }
            munmap((void *)m, n);
            done += n;
        }
        if (mode[0] == 'w') printf("wrote %llu bytes at 0x%llx\n", (unsigned long long)done, (unsigned long long)pa);
        else printf("verify: %s (%llu bad words)\n", bad ? "MISMATCH" : "OK", (unsigned long long)bad);
        return bad ? 1 : 0;
    }
    if (!strcmp(mode, "read") && argc >= 5) {
        uint64_t pa = strtoull(argv[2], NULL, 16), len = strtoull(argv[3], NULL, 0), done = 0;
        int fd = open(argv[4], O_WRONLY | O_CREAT | O_TRUNC, 0644);
        uint64_t *buf = malloc(CHUNK);
        while (done < len) {
            size_t n = (len - done) > CHUNK ? CHUNK : (size_t)(len - done);
            n = (n + 7) & ~7ul;
            volatile uint64_t *m = map_phys(mem, pa + done, n);
            for (size_t i = 0; i < n / 8; i++) buf[i] = m[i];
            munmap((void *)m, n);
            write(fd, buf, n);
            done += n;
        }
        return 0;
    }
    fprintf(stderr, "bad args\n");
    return 2;
}
