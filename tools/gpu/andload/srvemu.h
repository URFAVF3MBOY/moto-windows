#pragma once
#include <stddef.h>
#include <stdint.h>

#define SRVEMU_FD 1000
enum { SRVEMU_CTX_COMPUTE = 1, SRVEMU_CTX_TRANSFER = 2, SRVEMU_CTX_RENDER = 3 };

#define SRVEMU_TICKET_RENDER (1ull << 62)
typedef struct {
    uint64_t tail_ptrs_va, vheap_table_va, ppp_ms_ctl, mlists_va, pm_states_va, pm_secure_va;
    void *pm_states_cpu;
    uint32_t local_fw, local_max, global_fw, global_max;
    uint32_t u[14];
    uint32_t max_rts;
} srvemu_hwrt;
typedef struct { uint32_t hwrt_fw, ta_size, d3_size, pr_size; } srvemu_render_job;

typedef struct {
    void *(*alloc)(uint64_t size, void **bh);
    uint32_t (*fwaddr)(void *bh);
    int (*reserve)(uint64_t va, uint64_t len);
    int (*unreserve)(uint64_t va, uint64_t len);
    int (*map)(void *bh, uint64_t va, uint64_t offset, uint64_t len);
    int (*unmap)(uint64_t va, uint64_t len);
    void *(*ctx_create)(int type, const void *static_state, uint32_t static_size);
    void (*ctx_destroy)(void *ctx);
    int (*kick)(void *ctx, int type, const void *cmd, uint32_t size);
    void (*wait)(uint64_t timeout_us);
    int (*heap)(uint64_t base, uint64_t len);
    int (*freelist)(uint64_t state_va, void *state_cpu, uint64_t bufsize, uint32_t max, uint32_t init, uint32_t grow,
                    uint32_t threshold, uint32_t *fwaddr);
    int (*hwrt)(const srvemu_hwrt *h, uint32_t fwaddr[2]);
    void (*lock)(void);
    void (*unlock)(void);
    int (*kick_async)(void *ctx, int type, const void *cmd, uint32_t size, uint64_t *ticket);
    int (*done)(uint64_t ticket);
    void (*destroy)(int what, uint32_t fwaddr);
    void (*free)(void *bh);
    int (*cache_op)(void *cpu, uint64_t size, uint32_t op);
    void *(*foreign)(uint32_t allocation, uint32_t paging_queue, volatile uint64_t *paging_fence, void *cpu, uint64_t size);
    int (*wait_done)(uint64_t ticket, uint32_t ms);
    int (*trylock)(void);
    int (*gpu_wait)(void *ctx, uint64_t ticket);
    void (*wait_any)(uint64_t a, uint64_t b, uint32_t ms);
    int (*open_shared)(void *nt);
    int (*signal_shared)(int id, uint64_t value, uint64_t a, uint64_t b);
} srvemu_backend;
enum { SRVEMU_DESTROY_FREELIST = 1, SRVEMU_DESTROY_HWRT = 2 };

int srvemu_init(const char *reference_trace, const srvemu_backend *backend);
int srvemu_open(const char *path, int flags, int mode);
int srvemu_ioctl(int fd, unsigned long req, void *arg);
void *srvemu_mmap(void *addr, size_t len, int prot, int flags, int fd, int64_t off);
int srvemu_munmap(void *p, size_t len);
int srvemu_close(int fd);
int srvemu_import_fd(uint32_t allocation, uint32_t paging_queue, volatile uint64_t *paging_fence, void *cpu, uint64_t size,
                     uint64_t claim);
int srvemu_sync_wait(int fd, int timeout);
extern void (*srvemu_trace)(const char *, ...);
unsigned long __stdcall srvemu_ticks(void *arg);
int srvemu_open_shared_fence(void *nt);
int srvemu_signal_shared_fence(int id, uint64_t value);
int srvemu_dup(int fd);
unsigned srvemu_writes(void);
int srvemu_wait_writes(unsigned seen, uint32_t ms);
#ifdef _WIN32
extern __declspec(thread) void *srvemu_tag;
#endif
int srvemu_drop_tag(void *tag);
int srvemu_open_fds(void);
int srvemu_sync_merge(const char *name, int a, int b);
extern const srvemu_backend srvemu_fake;
#ifdef _WIN32
extern const srvemu_backend srvemu_kmt;
#endif
