static inline int
mw_level(void)
{
   static int level = -1;
   if (level < 0) {
      static const char *const names[] = { "chrome.exe", "msedge.exe" };
      const char *e = getenv("MW_D3D111");
      char exe[MAX_PATH] = "";
      int l = 0;
      if (e) {
         l = atoi(e);
      } else {
         GetModuleFileNameA(NULL, exe, sizeof(exe));
         const char *name = strrchr(exe, '\\');
         DWORD v = 1, n = sizeof(v);
         for (unsigned i = 0; name && i < sizeof(names) / sizeof(names[0]); i++)
            if (!_stricmp(name + 1, names[i]))
               l = 11;
         if (l && !RegGetValueA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services\\gpu", "Browser11",
                                RRF_RT_REG_DWORD, NULL, &v, &n) && !v)
            l = 0;
         v = 0; n = sizeof(v);
         if (name && !_stricmp(name + 1, "dwm.exe") &&
             !RegGetValueA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services\\gpu", "DirectFlip", RRF_RT_REG_DWORD, NULL, &v, &n) && v)
            l = 1;
      }
      level = l;
   }
   if (!level && GetEnvironmentVariableA("MW_PANEL", NULL, 0))
      level = 1;
   return level;
}
static inline bool
mw_d3d111(void)
{
   return !mw_d3d100() && mw_level() > 0;
}
