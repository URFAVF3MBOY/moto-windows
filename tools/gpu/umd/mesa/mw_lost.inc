static struct pipe_screen *
mw_zink_screen(struct sw_winsys *winsys, int *lost)
{
   static const char *const shell[] = { "ShellHost.exe", "StartMenuExperienceHost.exe", "ShellExperienceHost.exe",
      "SearchHost.exe", "TextInputHost.exe", "TabTip.exe", "ApplicationFrameHost.exe", "LockApp.exe", "explorer.exe", "dwm.exe" };
   struct pipe_screen *screen = zink_create_screen(winsys, NULL);
   char path[MAX_PATH], win[MAX_PATH], self[16], seen[16];
   snprintf(self, sizeof(self), "%lu", GetCurrentProcessId());
   if (screen) {
      SetEnvironmentVariableA("MW_GPU_WORKED", self);
      return screen;
   }
   DWORD got = GetEnvironmentVariableA("MW_GPU_WORKED", seen, sizeof(seen));
   *lost = got && got < sizeof(seen) && strcmp(seen, self) == 0;
   DWORD n = GetModuleFileNameA(NULL, path, sizeof(path));
   UINT w = GetWindowsDirectoryA(win, sizeof(win));
   const char *name = n && n < sizeof(path) ? strrchr(path, '\\') : NULL;
   if (*lost && name && w && w < sizeof(win) && _strnicmp(path, win, w) == 0) {
      for (unsigned i = 0; i < sizeof(shell) / sizeof(shell[0]); i++) {
         if (_stricmp(name + 1, shell[i]) == 0)
            TerminateProcess(GetCurrentProcess(), 0xC00002B6);
      }
   }
   return NULL;
}

