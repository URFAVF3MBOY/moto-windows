void
mw_shell_restarts(void)
{
   static const char *const shell[] = { "ShellHost.exe", "StartMenuExperienceHost.exe", "ShellExperienceHost.exe",
      "SearchHost.exe", "TextInputHost.exe", "TabTip.exe", "ApplicationFrameHost.exe", "LockApp.exe", "explorer.exe", "dwm.exe" };
   char path[MAX_PATH], win[MAX_PATH];
   DWORD n = GetModuleFileNameA(NULL, path, sizeof(path));
   UINT w = GetWindowsDirectoryA(win, sizeof(win));
   const char *name = n && n < sizeof(path) ? strrchr(path, '\\') : NULL;
   if (name && w && w < sizeof(win) && _strnicmp(path, win, w) == 0) {
      for (unsigned i = 0; i < sizeof(shell) / sizeof(shell[0]); i++) {
         if (_stricmp(name + 1, shell[i]) == 0)
            TerminateProcess(GetCurrentProcess(), 0xC00002B6);
      }
   }
}

int
mw_gpu_worked(void)
{
   char self[16], seen[16];
   snprintf(self, sizeof(self), "%lu", GetCurrentProcessId());
   DWORD got = GetEnvironmentVariableA("MW_GPU_WORKED", seen, sizeof(seen));
   return got && got < sizeof(seen) && strcmp(seen, self) == 0;
}

static struct pipe_screen *
mw_zink_screen(struct sw_winsys *winsys, int *lost)
{
   struct pipe_screen *screen = zink_create_screen(winsys, NULL);
   if (screen)
      return screen;
   *lost = mw_gpu_worked();
   if (*lost)
      mw_shell_restarts();
   return NULL;
}

void
mw_gpu_works(void)
{
   char self[16];
   snprintf(self, sizeof(self), "%lu", GetCurrentProcessId());
   SetEnvironmentVariableA("MW_GPU_WORKED", self);
}

