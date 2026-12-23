#pragma once
#include <stddef.h>
#include <stdint.h>
#define ANDL_DEV_FD0 1000
typedef struct {
    int (*open)(const char *path, int flags, int mode);
    int (*close)(int fd);
    int (*ioctl)(int fd, unsigned long req, void *arg);
    void *(*mmap)(void *addr, size_t len, int prot, int flags, int fd, int64_t off);
    int (*munmap)(void *p, size_t len);
    int (*sync_wait)(int fd, int timeout);
    int (*dup)(int fd);
    int (*sync_merge)(const char *name, int a, int b);
} andl_dev_ops;
extern andl_dev_ops andl_dev;
