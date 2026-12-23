/* MwGpuUmd (moto-windows): 2 and 4 samples, as Direct3D 10.1 needs them. When a device is made the runtime checks the
 * answers format family by format family and refuses the driver (887a0020) unless
 *  - every member that may be multisampled says the same, with the quality levels of the family's typeless format, and
 *  - the others (the depth and stencil views of the depth formats, XR_BIAS, the compressed ones) say no, with 0 levels.
 * So a family is asked as a whole. Programs kept on 10.0 (DWM) see none, as before. SPDX-License-Identifier: MIT */
#include "util/format/u_format.h"

static bool
mw_ms_family(struct pipe_screen *screen, DXGI_FORMAT Format, unsigned samples)
{
   static const unsigned char fam[][8] = {
      { 1, 2, 3, 4 },
      { 5, 6, 7, 8 },
      { 9, 10, 11, 12, 13, 14 },
      { 15, 16, 17, 18 },
      { 19, 20 },
      { 23, 24, 25 },
      { 26, 26 },
      { 27, 28, 29, 30, 31, 32 },
      { 33, 34, 35, 36, 37, 38 },
      { 39, 40, 41, 42, 43 },
      { 44, 45 },
      { 48, 49, 50, 51, 52 },
      { 53, 54, 55, 56, 57, 58, 59 },
      { 60, 61, 62, 63, 64 },
      { 65, 65 },
      { 90, 87, 91 },
      { 92, 88, 93 },
   };
   for (unsigned i = 0; i < ARRAY_SIZE(fam); i++) {
      if (!memchr(fam[i], (int)Format, sizeof(fam[i])))
         continue;
      for (unsigned k = 1; k < sizeof(fam[i]) && fam[i][k]; k++) {
         const enum pipe_format f = FormatTranslate((DXGI_FORMAT)fam[i][k], false);
         if (f == PIPE_FORMAT_NONE ||
             !screen->is_format_supported(screen, f, PIPE_TEXTURE_2D, samples, samples,
                                          util_format_is_depth_or_stencil(f) ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET))
            return false;
      }
      return true;
   }
   return false;
}

static UINT
mw_ms_levels(struct pipe_screen *screen, DXGI_FORMAT Format, UINT samples)
{
   if (mw_d3d100() || Format == DXGI_FORMAT_UNKNOWN)
      return 0;
   if (samples == 1)
      return mw_ms_family(screen, Format, 0);
   return (samples == 2 || samples == 4) && mw_ms_family(screen, Format, 4) && (samples == 4 || mw_ms_family(screen, Format, samples));
}

static UINT
mw_ms_caps(struct pipe_screen *screen, DXGI_FORMAT Format)
{
   if (!mw_ms_levels(screen, Format, 4))
      return 0;
   const enum pipe_format f = FormatTranslate(Format, false);
   return D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
          (util_format_is_depth_or_stencil(f) ? 0 : D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD);
}
