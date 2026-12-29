#pragma once
#ifdef __cplusplus
extern "C" {
#endif

typedef void (*MW_AP_CB)(void *Ctx, const unsigned char *Bssid, const unsigned char *Body, unsigned long BodyLen,
                         unsigned char Beacon, unsigned char Channel, int Rssi);

NTSTATUS MwConnsysMap(void);
BOOLEAN  MwConnsysStart(BOOLEAN ScanTestToo);
ULONG    MwConnsysScan(MW_AP_CB Cb, void *Ctx);
void     MwLog(int Level, const char *Fmt, ...);

typedef void (*MW_NOTIFY_CB)(void *Ctx);
typedef struct {
    unsigned short Status, Aid;
    unsigned char  Band;
    unsigned char  Rsn, Pairwise, Group, Akm;
    unsigned long  ReqLen, RespLen;
    unsigned char  Req[512], Resp[512];
} MW_CONNECT_RESULT;

unsigned long MwConnsysLinkKbps(void);
BOOLEAN  MwConnsysGetMac(unsigned char Mac[6]);
BOOLEAN  MwConnsysStartIo(void);
void     MwConnsysStopIo(void);
void     MwConnsysSetRxNotify(MW_NOTIFY_CB Cb, void *Ctx);
void     MwConnsysSetLinkLost(MW_NOTIFY_CB Cb, void *Ctx);
int      MwConnsysConnect(const unsigned char *Bssid, const unsigned char *Body, unsigned long BodyLen,
                          unsigned char Channel, MW_CONNECT_RESULT *Out);
void     MwConnsysDisconnect(void);
void     MwConnsysSetKey(int Pairwise, unsigned char KeyId, unsigned char Alg, const unsigned char *Key,
                         unsigned char KeyLen, const unsigned char *Rsc);
BOOLEAN  MwConnsysTx(const unsigned char *Eth, unsigned long Len);
BOOLEAN  MwConnsysRxWaiting(void);
ULONG    MwConnsysRxPop(unsigned char *Buf, unsigned long Cap);
void     MwConnsysCounters(unsigned long *Tx, unsigned long *Rx);
ULONG    MwConnsysRxPop80211(unsigned char *Buf, unsigned long Cap);
BOOLEAN  MwConnsysTx80211(const unsigned char *F, unsigned long Len);

#ifdef __cplusplus
}
#endif
