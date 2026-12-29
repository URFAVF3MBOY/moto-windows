typedef struct {
    void *Ctx;
    void (*At)(void *Ctx, const unsigned char *p, unsigned long n);
    void (*Packet)(void *Ctx, unsigned long chan, const unsigned char *p, unsigned long n);
} HWCB;
int HwOpen(const HWCB *cb);
int HwStart(volatile long *run);
int HwPoll(void);
int HwUp(void);
int HwAt(const unsigned char *p, unsigned long n);
int HwSend(unsigned long chan, const unsigned char *p, unsigned long n);
int HwRoom(void);
void HwStop(void);
void HwClose(void);
