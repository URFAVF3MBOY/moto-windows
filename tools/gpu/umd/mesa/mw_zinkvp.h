/* SPDX-License-Identifier: MIT */
#ifndef MW_ZINKVP_H
#define MW_ZINKVP_H
#include "pipe/p_state.h"
#ifdef __cplusplus
extern "C" {
#endif
struct mw_zink_rect {
   struct pipe_surface *dst;
   float x0, y0, x1, y1;
   struct pipe_scissor_state scissor;
   void *vs, *fs, *blend, *dsa, *rast, *velems;
   struct pipe_sampler_view *views[2];
   void *samplers[2];
   unsigned n;
   const void *constants;
   unsigned constants_size;
};
void mw_zink_rect(struct pipe_context *pctx, const struct mw_zink_rect *r);
#ifdef __cplusplus
}
#endif
#endif
