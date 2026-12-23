/* MwGpuUmd (moto-windows): what tgsi_to_nir cannot translate goes to C:\mwgpu\ttn.log instead of being
 * undefined behaviour in the release build (unreachable() there let DWM's shader compile run on into a
 * heap corruption). SPDX-License-Identifier: MIT */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
static void
mw_ttn_log(int line, const char *fmt, ...)
{
   FILE *f = fopen("C:\\mwgpu\\ttn.log", "a");
   if (!f)
      return;
   va_list ap;
   va_start(ap, fmt);
   fprintf(f, "tgsi_to_nir.c:%d: ", line);
   vfprintf(f, fmt, ap);
   fputc('\n', f);
   va_end(ap);
   fclose(f);
}
#define MW_TTN_UNREACHABLE(msg) do { mw_ttn_log(__LINE__, "%s", msg); abort(); } while (0)
