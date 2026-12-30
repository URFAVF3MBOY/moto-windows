/* SPDX-License-Identifier: MIT */
#ifndef MW_SM5_H
#define MW_SM5_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pipe_screen;
struct nir_shader;

struct mw_sig {
   uint8_t sv, reg, mask, type;
};

enum mw_sm5_buf { MW_SRV, MW_UAV, MW_COUNTER };

#define MW_NONE 255
#define MW_ICB_SLOT 14

struct mw_sm5_map {
   uint8_t ntex, nbuf, nimg;
   struct { uint8_t t, s, shadow; } tex[32];
   struct { uint8_t kind, reg; } buf[32];
   uint8_t img[32];
   uint32_t cbs;
   const uint32_t *icb;
   uint32_t icb_dwords;
   uint8_t hs_patch;
   uint8_t hs_cp, hs_spacing, hs_prim;
   uint32_t shared_size, group[3];
   bool unsupported;
};

struct mw_sm5_in {
   const uint32_t *code;
   const struct mw_sig *in, *out, *patch;
   unsigned nin, nout, npatch;
   uint8_t hs_patch, hs_cp, hs_spacing, hs_prim;
   void (*log)(const char *text);
   bool dump;
};

struct nir_shader *mw_sm5_to_nir(struct pipe_screen *screen, const struct mw_sm5_in *in, struct mw_sm5_map *map);

#ifdef __cplusplus
}
#endif
#endif
