#include <stddef.h>
#include <string.h>
typedef long NTSTATUS; typedef unsigned long ULONG; typedef unsigned short USHORT; typedef unsigned long long U64; typedef void *PVOID; typedef void *HANDLE; typedef unsigned char U8;
typedef struct { USHORT Length, MaximumLength; const USHORT *Buffer; } US;
typedef struct { ULONG Length; HANDLE Root; US *Name; ULONG Attributes; PVOID Sd, Qos; } OA;
typedef struct { U64 Status, Info; } IOS;
typedef struct { long long Created, Accessed, Written, Changed, Alloc, End; ULONG Attr, Pad; } NOI;
#ifndef PCTEST
#define ZW __declspec(dllimport) NTSTATUS
__declspec(dllimport) void RtlTimeToTimeFields(long long *t, short *f);
#else
#define ZW NTSTATUS __stdcall
void __stdcall RtlTimeToTimeFields(long long *t, short *f);
#endif
ZW ZwCreateFile(HANDLE *h, ULONG acc, OA *o, IOS *io, long long *sz, ULONG attr, ULONG share, ULONG disp, ULONG opt, PVOID ea, ULONG eal);
ZW ZwReadFile(HANDLE f, HANDLE e, PVOID a, PVOID c, IOS *io, PVOID b, ULONG n, long long *at, ULONG *k);
ZW ZwWriteFile(HANDLE f, HANDLE e, PVOID a, PVOID c, IOS *io, PVOID b, ULONG n, long long *at, ULONG *k);
ZW ZwQueryInformationFile(HANDLE f, IOS *io, PVOID b, ULONG n, ULONG c);
ZW ZwSetInformationFile(HANDLE f, IOS *io, PVOID b, ULONG n, ULONG c);
ZW ZwQueryDirectoryFile(HANDLE f, HANDLE e, PVOID a, PVOID c, IOS *io, PVOID b, ULONG n, ULONG cl, U8 single, US *name, U8 restart);
ZW ZwFlushBuffersFile(HANDLE f, IOS *io);
ZW ZwClose(HANDLE h);
typedef struct { const U8 *p; ULONG n; } DATA;
typedef struct { U8 *p; ULONG n, most, count; } OUT;
static void add(OUT *o, const void *p, ULONG n) { ULONG z = (n + 3) & ~3u; if (o->n + 4 + z > o->most) return; memcpy(o->p + o->n, &n, 4); memset(o->p + o->n + 4 + (z ? z - 4 : 0), 0, z ? 4 : 0); memcpy(o->p + o->n + 4, p, n); o->n += 4 + z; o->count++; }
static void word(OUT *o, ULONG v) { add(o, &v, 4); }
void S(const char *s); void X(ULONG v); int post(ULONG q, U8 *p, ULONG n); ULONG product(U8 *to); ULONG rnd(void); void drdi(ULONG at, const U8 *p, ULONG n);
int fsopen(const USHORT *root); void fsclose(void); void fspacket(const U8 *p, ULONG n);
