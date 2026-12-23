/*
 * qdc: what Windows' display configuration API (CCD) says about the displays: QueryDisplayConfig for all and for
 * the active paths, and the DisplayConfigGetDeviceInfo requests for each path's source and target. DWM gave up on
 * the PowerVR when QueryDisplayConfig failed with E_INVALIDARG; this shows which call and which request fails.
 * SPDX-License-Identifier: MIT
 */
#include <windows.h>
#include <stdio.h>

static const char *src_names[] = { "?", "SOURCE_NAME", "TARGET_NAME", "TARGET_PREFERRED_MODE", "ADAPTER_NAME",
                                   "SET_TARGET_PERSISTENCE", "TARGET_BASE_TYPE", "SUPPORT_VIRTUAL_RESOLUTION",
                                   "SET_SUPPORT_VIRTUAL_RESOLUTION", "ADVANCED_COLOR_INFO",
                                   "SET_ADVANCED_COLOR_STATE", "SDR_WHITE_LEVEL" };

static void info(UINT32 type, LUID luid, UINT32 id, UINT32 size)
{
   union { DISPLAYCONFIG_DEVICE_INFO_HEADER h; BYTE b[1024]; } u;
   memset(&u, 0, sizeof(u));
   u.h.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)type;
   u.h.size = size;
   u.h.adapterId = luid;
   u.h.id = id;
   LONG r = DisplayConfigGetDeviceInfo(&u.h);
   printf("    %-28s id %u: %ld", type < 12 ? src_names[type] : "?", id, r);
   if (r == 0 && type == DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME)
      printf("  %ls", ((DISPLAYCONFIG_SOURCE_DEVICE_NAME *)&u)->viewGdiDeviceName);
   if (r == 0 && type == DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME) {
      DISPLAYCONFIG_TARGET_DEVICE_NAME *t = (DISPLAYCONFIG_TARGET_DEVICE_NAME *)&u;
      printf("  '%ls' tech %d conn %u path %ls", t->monitorFriendlyDeviceName, (int)t->outputTechnology,
             t->connectorInstance, t->monitorDevicePath);
   }
   if (r == 0 && type == DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE) {
      DISPLAYCONFIG_TARGET_PREFERRED_MODE *m = (DISPLAYCONFIG_TARGET_PREFERRED_MODE *)&u;
      printf("  %ux%u", m->width, m->height);
   }
   if (r == 0 && type == DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME)
      printf("  %ls", ((DISPLAYCONFIG_ADAPTER_NAME *)&u)->adapterDevicePath);
   printf("\n");
}

static void query(UINT32 flags, const char *what)
{
   UINT32 np = 0, nm = 0;
   LONG r = GetDisplayConfigBufferSizes(flags, &np, &nm);
   printf("%s: GetDisplayConfigBufferSizes %ld, %u paths, %u modes\n", what, r, np, nm);
   if (r)
      return;
   DISPLAYCONFIG_PATH_INFO *p = calloc(np + 1, sizeof(*p));
   DISPLAYCONFIG_MODE_INFO *m = calloc(nm + 1, sizeof(*m));
   r = QueryDisplayConfig(flags, &np, p, &nm, m, NULL);
   printf("%s: QueryDisplayConfig %ld, %u paths, %u modes\n", what, r, np, nm);
   if (r)
      return;
   for (UINT32 i = 0; i < np; i++) {
      DISPLAYCONFIG_PATH_INFO *q = &p[i];
      printf("  path %u: flags %x, source %08lx:%08lx id %u mode %u, target %08lx:%08lx id %u mode %u tech %d "
             "rotation %d scaling %d refresh %u/%u scanline %d available %d status %x\n", i, q->flags,
             q->sourceInfo.adapterId.HighPart, q->sourceInfo.adapterId.LowPart, q->sourceInfo.id,
             q->sourceInfo.modeInfoIdx, q->targetInfo.adapterId.HighPart, q->targetInfo.adapterId.LowPart,
             q->targetInfo.id, q->targetInfo.modeInfoIdx, (int)q->targetInfo.outputTechnology,
             (int)q->targetInfo.rotation, (int)q->targetInfo.scaling, q->targetInfo.refreshRate.Numerator,
             q->targetInfo.refreshRate.Denominator, (int)q->targetInfo.scanLineOrdering,
             q->targetInfo.targetAvailable, q->targetInfo.statusFlags);
      if (!(q->flags & DISPLAYCONFIG_PATH_ACTIVE) && i > 4)
         continue;
      info(DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, q->sourceInfo.adapterId, q->sourceInfo.id,
           sizeof(DISPLAYCONFIG_SOURCE_DEVICE_NAME));
      info(DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, q->targetInfo.adapterId, q->targetInfo.id,
           sizeof(DISPLAYCONFIG_TARGET_DEVICE_NAME));
      info(DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE, q->targetInfo.adapterId, q->targetInfo.id,
           sizeof(DISPLAYCONFIG_TARGET_PREFERRED_MODE));
      info(DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, q->targetInfo.adapterId, 0, sizeof(DISPLAYCONFIG_ADAPTER_NAME));
      info(DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_BASE_TYPE, q->targetInfo.adapterId, q->targetInfo.id,
           sizeof(DISPLAYCONFIG_TARGET_BASE_TYPE));
      info(DISPLAYCONFIG_DEVICE_INFO_GET_SUPPORT_VIRTUAL_RESOLUTION, q->targetInfo.adapterId, q->targetInfo.id,
           sizeof(DISPLAYCONFIG_SUPPORT_VIRTUAL_RESOLUTION));
      info(DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, q->targetInfo.adapterId, q->targetInfo.id,
           sizeof(DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO));
      info(DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, q->targetInfo.adapterId, q->targetInfo.id,
           sizeof(DISPLAYCONFIG_SDR_WHITE_LEVEL));
   }
   for (UINT32 i = 0; i < nm; i++) {
      DISPLAYCONFIG_MODE_INFO *x = &m[i];
      printf("  mode %u: type %d id %u", i, (int)x->infoType, x->id);
      if (x->infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
         printf(" source %ux%u format %d at %ld,%ld", x->sourceMode.width, x->sourceMode.height,
                (int)x->sourceMode.pixelFormat, x->sourceMode.position.x, x->sourceMode.position.y);
      else if (x->infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
         DISPLAYCONFIG_VIDEO_SIGNAL_INFO *s = &x->targetMode.targetVideoSignalInfo;
         printf(" target active %ux%u total %ux%u vsync %u/%u hsync %u/%u pixel %llu standard %x scanline %d",
                s->activeSize.cx, s->activeSize.cy, s->totalSize.cx, s->totalSize.cy, s->vSyncFreq.Numerator,
                s->vSyncFreq.Denominator, s->hSyncFreq.Numerator, s->hSyncFreq.Denominator,
                (unsigned long long)s->pixelRate, s->videoStandard, (int)s->scanLineOrdering);
      }
      printf("\n");
   }
}

static int relaunch(void)
{
   DWORD sess = WTSGetActiveConsoleSessionId(), cur = 0;
   ProcessIdToSessionId(GetCurrentProcessId(), &cur);
   if (cur == sess || sess == 0xFFFFFFFF)
      return -1;
   HANDLE tok, dup;
   if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &tok) ||
       !DuplicateTokenEx(tok, MAXIMUM_ALLOWED, NULL, SecurityImpersonation, TokenPrimary, &dup) ||
       !SetTokenInformation(dup, TokenSessionId, &sess, sizeof(sess))) {
      printf("token: %lu\n", GetLastError());
      return 1;
   }
   SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
   HANDLE out = CreateFileA("C:\\mwgpu\\qdc.txt", GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
   STARTUPINFOA si = { sizeof(si) };
   char desk[64] = "default";
   HDESK in = OpenInputDesktop(0, FALSE, GENERIC_READ);
   if (in) {
      DWORD n;
      GetUserObjectInformationA(in, UOI_NAME, desk, sizeof(desk), &n);
      CloseDesktop(in);
   }
   FILE *dw = fopen("C:\\mwgpu\\qdc-winlogon", "r");
   if (dw) {
      fclose(dw);
      strcpy(desk, "winlogon");
   }
   char deskPath[80];
   snprintf(deskPath, sizeof(deskPath), "winsta0\\%s", desk);
   si.lpDesktop = deskPath;
   si.dwFlags = STARTF_USESTDHANDLES;
   si.hStdOutput = si.hStdError = out;
   PROCESS_INFORMATION pi;
   char line[MAX_PATH + 16];
   GetModuleFileNameA(NULL, line, MAX_PATH);
   if (!CreateProcessAsUserA(dup, NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
      printf("CreateProcessAsUser: %lu\n", GetLastError());
      return 1;
   }
   WaitForSingleObject(pi.hProcess, 20000);
   CloseHandle(out);
   printf("ran in session %lu on %s, output in C:\\mwgpu\\qdc.txt\n", sess, deskPath);
   return 0;
}

int main(int argc, char **argv)
{
   if (relaunch() >= 0)
      return 0;
   setvbuf(stdout, NULL, _IONBF, 0);
   DISPLAY_DEVICEW dd = { sizeof(dd) };
   for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++, dd.cb = sizeof(dd))
      printf("display device %lu: %ls '%ls' flags %lx\n", i, dd.DeviceName, dd.DeviceString, dd.StateFlags);
   FILE *sdc = fopen("C:\\mwgpu\\qdc-sdc", "r");
   if (sdc) {
      fclose(sdc);
      static const struct { UINT32 f; const char *n; } t[] = {
         { SDC_APPLY | SDC_TOPOLOGY_INTERNAL, "internal" },
         { SDC_APPLY | SDC_TOPOLOGY_EXTERNAL, "external" },
         { SDC_APPLY | SDC_TOPOLOGY_EXTEND, "extend" },
         { SDC_APPLY | SDC_TOPOLOGY_CLONE, "clone" },
         { SDC_APPLY | SDC_USE_DATABASE_CURRENT, "database current" },
      };
      for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
         printf("SetDisplayConfig(%s): %ld\n", t[i].n, SetDisplayConfig(0, NULL, 0, NULL, t[i].f));
   }
   FILE *arg = fopen("C:\\mwgpu\\qdc-reset", "r");
   if (argc > 1 || arg) {
      if (arg)
         fclose(arg);
      DEVMODEW dm = { 0 };
      dm.dmSize = sizeof(dm);
      BOOL ok = EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm);
      printf("current mode: %d, %lux%lu %lu Hz\n", ok, dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency);
      LONG r = ChangeDisplaySettingsExW(NULL, &dm, NULL, CDS_RESET, NULL);
      printf("ChangeDisplaySettingsEx(CDS_RESET): %ld\n", r);
   }
   query(QDC_ALL_PATHS, "all");
   query(QDC_ONLY_ACTIVE_PATHS, "active");
   query(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, "active+virtual");
   query(QDC_DATABASE_CURRENT, "database");
   return 0;
}
