#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define F2FS_IOCTL_MAGIC          0xf5
#define F2FS_IOC_GARBAGE_COLLECT  _IOW(F2FS_IOCTL_MAGIC, 6, uint32_t)
#define F2FS_IOC_RESIZE_FS        _IOW(F2FS_IOCTL_MAGIC, 16, uint64_t)
#define BLKS_PER_SEG              512

static char sysdir[256];
static volatile int resize_done;

static long long sysval(const char *name)
{
    char p[320], buf[64];
    snprintf(p, sizeof(p), "%s/%s", sysdir, name);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return -1;
    int n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    return strtoll(buf, NULL, 10);
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

struct job { int fd; uint64_t blocks; int err; };

static void *resize_thread(void *arg)
{
    struct job *j = arg;
    j->err = ioctl(j->fd, F2FS_IOC_RESIZE_FS, &j->blocks) < 0 ? errno : 0;
    resize_done = 1;
    return NULL;
}

static void compact(int fd)
{
    long long best = sysval("free_segments"), last_gain_at = 0, calls = 0;
    double t0 = now(), tp = t0;
    fprintf(stderr, "compacting: free segments %lld, dirty %lld\n", best, sysval("dirty_segments"));
    for (;;) {
        uint32_t sync = 1;
        if (ioctl(fd, F2FS_IOC_GARBAGE_COLLECT, &sync) < 0 && errno != EAGAIN) {
            fprintf(stderr, "compact: GC ioctl stopped: %s\n", strerror(errno));
            break;
        }
        calls++;
        long long fr = sysval("free_segments");
        if (fr > best) { best = fr; last_gain_at = calls; }
        if (calls - last_gain_at >= 300) break;
        if (now() - tp >= 5) {
            tp = now();
            fprintf(stderr, "compacting: %lld GC rounds, free segments %lld, dirty %lld (%.0fs)\n",
                    calls, fr, sysval("dirty_segments"), tp - t0);
        }
    }
    fprintf(stderr, "compaction done: %lld GC rounds, free segments %lld, dirty %lld\n",
            calls, sysval("free_segments"), sysval("dirty_segments"));
}

static int shrink_to(int fd, uint64_t blocks)
{
    struct job j = { fd, blocks, 0 };
    pthread_t th;
    long long moved0 = sysval("moved_blocks_foreground");
    double t0 = now(), tp = t0;

    fprintf(stderr, "shrinking to %llu blocks (%.2f GiB)...\n",
            (unsigned long long)blocks, blocks * 4096.0 / (1ull << 30));
    resize_done = 0;
    pthread_create(&th, NULL, resize_thread, &j);
    while (!resize_done) {
        usleep(200000);
        if (now() - tp < 5) continue;
        tp = now();
        long long s = sysval("resize_start_seg"), e = sysval("resize_end_seg"), c = sysval("resize_cur_seg");
        long long mv = sysval("moved_blocks_foreground") - moved0;
        double mib = mv * 4096.0 / (1 << 20);
        if (s >= 0 && e > s && c >= s)
            fprintf(stderr, "  %5.1f%%  segment %lld of %lld-%lld  moved %.0f MiB  %.1f MiB/s  (%.0fs)\n",
                    (c - s) * 100.0 / (e - s + 1), c, s, e, mib, mib / (tp - t0), tp - t0);
        else
            fprintf(stderr, "  moved %.0f MiB  %.1f MiB/s  (%.0fs, no progress counters: unpatched kernel)\n",
                    mib, mib / (tp - t0), tp - t0);
        long long wb = sysval("resize_wrong_bits");
        if (wb > 0) fprintf(stderr, "  WARNING: kernel reports %lld wrongly set bits\n", wb);
    }
    pthread_join(th, NULL);
    if (j.err) {
        fprintf(stderr, "F2FS_IOC_RESIZE_FS failed: %s (%d)\n", strerror(j.err), j.err);
        return 1;
    }
    fprintf(stderr, "ok (%.0fs)\n", now() - t0);
    return 0;
}

int main(int argc, char **argv)
{
    int steps = 1, do_compact = 1;
    if (argc < 3) {
        fprintf(stderr, "usage: f2fs_resize <path> <new_block_count> [--steps N] [--no-compact]\n");
        return 2;
    }
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--steps") && i + 1 < argc) steps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-compact")) do_compact = 0;
    }
    if (steps < 1) steps = 1;
    uint64_t target = strtoull(argv[2], NULL, 0);
    int fd = open(argv[1], O_RDONLY | O_DIRECTORY);
    if (fd < 0) { perror(argv[1]); return 1; }

    struct stat st;
    char link[256], path[64];
    fstat(fd, &st);
    snprintf(path, sizeof(path), "/sys/dev/block/%u:%u", major(st.st_dev), minor(st.st_dev));
    ssize_t n = readlink(path, link, sizeof(link) - 1);
    if (n > 0) {
        link[n] = 0;
        snprintf(sysdir, sizeof(sysdir), "/sys/fs/f2fs/%s", strrchr(link, '/') + 1);
    }
    long long cur_blocks = -1;
    fprintf(stderr, "f2fs sysfs: %s\n", sysdir);

    if (do_compact) compact(fd);

    if (steps > 1) {
        char devp[64];
        snprintf(devp, sizeof(devp), "/dev/block/%s", strrchr(sysdir, '/') + 1);
        int dfd = open(devp, O_RDONLY);
        uint64_t bc = 0;
        if (dfd >= 0 && pread(dfd, &bc, 8, 1024 + 36) == 8) cur_blocks = (long long)bc;
        if (dfd >= 0) close(dfd);
        if (cur_blocks <= 0 || (uint64_t)cur_blocks <= target) {
            fprintf(stderr, "cannot read the current size, doing one step\n");
            steps = 1;
        }
    }
    for (int s = 1; s <= steps; s++) {
        uint64_t b = target;
        if (s < steps) {
            b = cur_blocks - ((uint64_t)(cur_blocks - target) * s) / steps;
            b -= b % BLKS_PER_SEG;
        }
        if (steps > 1) fprintf(stderr, "step %d of %d\n", s, steps);
        if (shrink_to(fd, b)) return 1;
    }
    return 0;
}
