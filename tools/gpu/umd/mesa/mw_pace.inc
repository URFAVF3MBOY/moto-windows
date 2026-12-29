#ifndef MW_PACE_INC
#define MW_PACE_INC

#define MW_PACE_FRAMES 24

typedef struct {
   DWORD tid;
   int frames, state, skip, held;
   HANDLE timer;
   double last, start, base, sleep, good, wait;
   ULONGLONG cpu;
   double cpu_at, retry, backoff;
} mw_pacer;

static double
mw_pace_now(void)
{
   static double per_ms;
   LARGE_INTEGER v;
   if (per_ms == 0) {
      QueryPerformanceFrequency(&v);
      per_ms = (double)v.QuadPart / 1000.0;
   }
   QueryPerformanceCounter(&v);
   return (double)v.QuadPart / per_ms;
}

static ULONGLONG
mw_pace_cpu(void)
{
   FILETIME c, e, k, u;
   if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u))
      return 0;
   return (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
}

static int
mw_pace_on(void)
{
   static int on = -1;
   if (on < 0) {
      char e[8];
      DWORD v = 1, n = sizeof v;
      if (GetEnvironmentVariableA("MW_PACE", e, sizeof e))
         v = e[0] != '0';
      else if (RegGetValueA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services\\gpu", "MwPace", RRF_RT_REG_DWORD, NULL, &v, &n))
         v = 1;
      on = v != 0;
   }
   return on;
}

static void
mw_pace_window(mw_pacer *p, int state, double sleep, double now)
{
   p->state = state;
   p->sleep = sleep;
   p->frames = 0;
   p->start = now;
}

static void
mw_pace(void)
{
   static mw_pacer all[4];
   DWORD tid = GetCurrentThreadId();
   mw_pacer *p = NULL;
   double now, gap;
   int i;

   if (!mw_pace_on())
      return;
   for (i = 0; i < 4 && !p; i++) {
      if (all[i].tid == tid || (!all[i].tid && !InterlockedCompareExchange((volatile LONG *)&all[i].tid, (LONG)tid, 0)))
         p = &all[i];
   }
   if (!p)
      return;
   now = mw_pace_now();
   if (!p->timer) {
      p->timer = CreateWaitableTimerExW(NULL, NULL, 2 , TIMER_ALL_ACCESS);
      if (!p->timer) {
         p->timer = INVALID_HANDLE_VALUE;
      }
      p->last = now;
      p->backoff = 2000;
      p->cpu = mw_pace_cpu();
      p->cpu_at = now;
      mw_pace_window(p, 0, 0, now);
      return;
   }
   if (p->timer == INVALID_HANDLE_VALUE)
      return;
   gap = now - p->last;
   p->last = now;
   if (gap > 150) {
      p->cpu = mw_pace_cpu();
      p->cpu_at = now;
      p->skip = 0;
      mw_pace_window(p, 0, 0, now);
      return;
   }
   if (p->state && gap > p->base * 1.3)
      p->skip = 2;

   if (++p->frames >= MW_PACE_FRAMES) {
      double mean = (now - p->start) / p->frames;
      double limit = p->base * 1.015 + 0.05;
      if (p->state == 0) {
         ULONGLONG cpu = mw_pace_cpu();
         double busy = (double)(cpu - p->cpu) / 10000.0 / (now - p->cpu_at);
         p->base = mean;
         if (mean < 3.0 || busy < 0.6 || now < p->retry) {
            p->good = 0;
            mw_pace_window(p, 0, 0, now);
         } else if (p->good > 0) {
            mw_pace_window(p, 2, p->good, now);
            p->held = 0;
         } else {
            mw_pace_window(p, 1, mean * 0.12, now);
         }
      } else if (p->state == 1) {
         if (mean <= limit && p->sleep < p->base * 0.92) {
            p->good = p->sleep;
            mw_pace_window(p, 1, p->sleep + p->base * 0.08, now);
         } else {
            p->good = mean <= limit ? p->sleep : p->good - p->base * 0.04;
            if (p->good < p->base * 0.1) {
               p->good = 0;
               p->retry = now + p->backoff;
               p->backoff = p->backoff < 30000 ? p->backoff * 2 : 60000;
               mw_pace_window(p, 0, 0, now);
            } else {
               p->backoff = 2000;
               p->held = 0;
               mw_pace_window(p, 2, p->good, now);
            }
         }
      } else {
         if (mean > limit || mean < p->base * 0.97) {
            p->good = p->good * 0.75 > p->base * 0.1 ? p->good * 0.75 : 0;
            mw_pace_window(p, 0, 0, now);
         } else if (++p->held >= 40) {
            mw_pace_window(p, 0, 0, now);
            p->held = 0;
            p->good = 0;
         } else {
            mw_pace_window(p, 2, p->good, now);
         }
      }
      p->cpu = mw_pace_cpu();
      p->cpu_at = now;
   }
   if (p->skip > 0) {
      p->skip--;
   } else if (p->sleep > 0) {
      LARGE_INTEGER due;
      due.QuadPart = -(LONGLONG)(p->sleep * 10000.0);
      if (SetWaitableTimer(p->timer, &due, 0, NULL, NULL, FALSE))
         WaitForSingleObject(p->timer, 100);
   }
}

static char *mw_swap_from;

static __declspec(noinline) void
mw_swap_seen(void)
{
   static int off = -1;
   void *f[4];
   HMODULE gl = GetModuleHandleA("opengl32.dll"), m;
   if (off < 0)
      off = GetEnvironmentVariableA("MW_SWAPWAIT", NULL, 0) != 0;
   if (off || mw_swap_from || !gl)
      return;
   for (int i = 0, n = CaptureStackBackTrace(1, 4, f, NULL); i < n; i++) {
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (char *)f[i], &m) && m == gl) {
         mw_swap_from = (char *)f[i];
         return;
      }
   }
}

int mw_swap_finish(void);
__declspec(noinline) int
mw_swap_finish(void)
{
   void *f[5];
   if (!mw_swap_from)
      return 0;
   for (int i = 0, n = CaptureStackBackTrace(1, 5, f, NULL); i < n; i++)
      if ((char *)f[i] < mw_swap_from && (char *)f[i] > mw_swap_from - 0x80)
         return 1;
   return 0;
}

#endif
