#include <fcntl.h>
#include <linux/loop.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#ifndef LOOP_CONFIGURE
#define LOOP_CONFIGURE 0x4C0A
struct loop_config {
    uint32_t fd;
    uint32_t block_size;
    struct loop_info64 info;
    uint64_t __reserved[8];
};
#endif

int main(int argc, char **argv)
{
    if (argc != 4) { fprintf(stderr, "usage: loop4k <device> <offset_bytes> <size_bytes>\n"); return 2; }
    int bfd = open(argv[1], O_RDWR | O_CLOEXEC);
    if (bfd < 0) { perror(argv[1]); return 1; }
    int ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    if (ctl < 0) { perror("/dev/loop-control"); return 1; }
    int n = ioctl(ctl, LOOP_CTL_GET_FREE);
    if (n < 0) { perror("LOOP_CTL_GET_FREE"); return 1; }
    char path[64];
    snprintf(path, sizeof(path), "/dev/block/loop%d", n);
    for (int i = 0; i < 20 && access(path, F_OK) != 0; i++) usleep(100000);
    if (access(path, F_OK) != 0 && mknod(path, S_IFBLK | 0600, makedev(7, n)) != 0) { perror("mknod"); return 1; }
    int lfd = open(path, O_RDWR | O_CLOEXEC);
    if (lfd < 0) { perror(path); return 1; }

    struct loop_config c;
    memset(&c, 0, sizeof(c));
    c.fd = bfd;
    c.block_size = 4096;
    c.info.lo_offset = strtoull(argv[2], NULL, 0);
    c.info.lo_sizelimit = strtoull(argv[3], NULL, 0);
    c.info.lo_flags = LO_FLAGS_DIRECT_IO;
    strncpy((char *)c.info.lo_file_name, argv[1], LO_NAME_SIZE - 1);
    if (ioctl(lfd, LOOP_CONFIGURE, &c) < 0) {
        c.info.lo_flags = 0;
        if (ioctl(lfd, LOOP_CONFIGURE, &c) < 0) { perror("LOOP_CONFIGURE"); return 1; }
    }
    printf("%s\n", path);
    return 0;
}
