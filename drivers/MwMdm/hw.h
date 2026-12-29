typedef struct {
    void *Ctx;
    void (*At)(void *Ctx, const unsigned char *p, unsigned n);
    void (*Packet)(void *Ctx, unsigned chan, const unsigned char *p, unsigned n);
} HWCB;
int HwOpen(const HWCB *cb);
int HwStart(volatile long *run);
int HwPoll(void);
int HwUp(void);
int HwAt(const unsigned char *p, unsigned n);
int HwSend(unsigned chan, const unsigned char *p, unsigned n);
int HwRoom(void);
void HwStop(void);
void HwClose(void);
