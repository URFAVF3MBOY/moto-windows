#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 3 || (argv[1][0] != 'r' && argv[1][0] != 'w') || (argv[1][0] == 'w' && argc < 4)) {
        fprintf(stderr, "usage: mmio r <addr> [count] | mmio w <addr> <value>\n");
        return 2;
    }
    uint64_t pa = strtoull(argv[2], NULL, 16) & ~3ull;
    unsigned n = argv[1][0] == 'r' && argc > 3 ? (unsigned)strtoul(argv[3], NULL, 0) : 1;
    uint64_t page = pa & ~0xFFFull, end = (pa + n * 4 + 0xFFF) & ~0xFFFull;
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { perror("/dev/mem"); return 1; }
    void *m = mmap(NULL, end - page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)page);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    volatile uint32_t *r = (volatile uint32_t *)((char *)m + (pa - page));
    if (argv[1][0] == 'w') {
        r[0] = (uint32_t)strtoul(argv[3], NULL, 16);
        n = 1;
    }
    for (unsigned i = 0; i < n; i++)
        printf("%09llx: %08x\n", (unsigned long long)(pa + i * 4), r[i]);
    return 0;
}
