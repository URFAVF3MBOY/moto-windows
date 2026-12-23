#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *want = argc > 1 ? argv[1] : "ILITEK_TDDI";
    DIR *d = opendir("/dev/input");
    struct dirent *e;
    char path[300], name[256];
    int fd = -1;

    if (!d) { perror("/dev/input"); return 1; }
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5)) continue;
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int f = open(path, O_RDONLY);
        if (f < 0) continue;
        name[0] = 0;
        ioctl(f, EVIOCGNAME(sizeof name), name);
        if (!strcmp(name, want)) { fd = f; break; }
        close(f);
    }
    closedir(d);
    if (fd < 0) { fprintf(stderr, "%s not found\n", want); return 1; }
    if (ioctl(fd, EVIOCGRAB, 1)) { perror("EVIOCGRAB"); return 1; }
    printf("grabbed %s (%s)\n", path, want);
    fflush(stdout);
    char buf[4096];
    while (read(fd, buf, sizeof buf) > 0) ;
    return 0;
}
