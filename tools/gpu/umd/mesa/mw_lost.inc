static struct pipe_screen *
mw_zink_screen(struct sw_winsys *winsys, int *lost)
{
   static volatile LONG worked;
   static const char *const shell[] = { "ShellHost.exe", "StartMenuExperienceHost.exe", "ShellExperienceHost.exe",
      "SearchHost.exe", "TextInputHost.exe", "TabTip.exe", "ApplicationFrameHost.exe", "LockApp.exe", "explorer.exe", "dwm.exe" };
   struct pipe_screen *screen = zink_create_screen(winsys, NULL);
   char path[MAX_PATH], win[MAX_PATH];
   if (screen) {
      InterlockedExchange(&worked, 1);
      return screen;
   }
   *lost = worked != 0;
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

