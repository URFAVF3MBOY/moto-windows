/* SPDX-License-Identifier: MIT */
#include "util/u_draw.h"
#include "mw_zinkvp.h"
void
mw_zink_rect(struct pipe_context *pctx, const struct mw_zink_rect *r)
{
   struct zink_context *ctx = zink_context(pctx);
   struct blitter_context *b = ctx->blitter;
   struct pipe_framebuffer_state fb = { 0 };
   struct pipe_viewport_state vp = { 0 };
   struct pipe_stencil_ref ref = { 0 };
   struct pipe_constant_buffer cb = { 0 };

   zink_blit_begin(ctx, ZINK_BLIT_SAVE_FB | ZINK_BLIT_SAVE_FS | ZINK_BLIT_SAVE_TEXTURES | ZINK_BLIT_SAVE_FS_CONST_BUF);
   util_blitter_set_running_flag(b);
   pctx->bind_blend_state(pctx, r->blend);
   pctx->bind_depth_stencil_alpha_state(pctx, r->dsa);
   pctx->bind_rasterizer_state(pctx, r->rast);
   pctx->bind_vertex_elements_state(pctx, r->velems);
   pctx->bind_vs_state(pctx, r->vs);
   pctx->bind_gs_state(pctx, NULL);
   pctx->bind_tcs_state(pctx, NULL);
   pctx->bind_tes_state(pctx, NULL);
   pctx->bind_fs_state(pctx, r->fs);
   pctx->set_stream_output_targets(pctx, 0, NULL, NULL, 0);
   pctx->set_stencil_ref(pctx, ref);
   pctx->set_sample_mask(pctx, ~0);
   pctx->set_min_samples(pctx, 1);
   fb.width = r->dst->width;
   fb.height = r->dst->height;
   fb.nr_cbufs = 1;
   fb.cbufs[0] = r->dst;
   pctx->set_framebuffer_state(pctx, &fb);
   vp.scale[0] = (r->x1 - r->x0) * 0.5f;
   vp.scale[1] = (r->y1 - r->y0) * 0.5f;
   vp.scale[2] = 1.0f;
   vp.translate[0] = (r->x1 + r->x0) * 0.5f;
   vp.translate[1] = (r->y1 + r->y0) * 0.5f;
   vp.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
   vp.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
   vp.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
   vp.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
   pctx->set_viewport_states(pctx, 0, 1, &vp);
   pctx->set_scissor_states(pctx, 0, 1, &r->scissor);
   pctx->bind_sampler_states(pctx, MESA_SHADER_FRAGMENT, 0, r->n, (void **)r->samplers);
   pctx->set_sampler_views(pctx, MESA_SHADER_FRAGMENT, 0, r->n, 0, false, (struct pipe_sampler_view **)r->views);
   cb.user_buffer = r->constants;
   cb.buffer_size = r->constants_size;
   pctx->set_constant_buffer(pctx, MESA_SHADER_FRAGMENT, 0, false, &cb);
   util_draw_arrays(pctx, MESA_PRIM_TRIANGLE_STRIP, 0, 4);

   util_blitter_restore_vertex_states(b);
   util_blitter_restore_fragment_states(b);
   util_blitter_restore_textures(b);
   util_blitter_restore_constant_buffer_state(b);
   util_blitter_restore_fb_state(b);
   util_blitter_unset_running_flag(b);
}

bool mw_zs_part_clear(struct zink_context *ctx, unsigned bits, double depth, unsigned stencil);
bool
mw_zs_part_clear(struct zink_context *ctx, unsigned bits, double depth, unsigned stencil)
{
   const struct pipe_framebuffer_state *fb = &ctx->fb_state;
   static const union pipe_color_union none = { 0 };
   bits &= PIPE_CLEAR_DEPTHSTENCIL;
   if (!bits || bits == PIPE_CLEAR_DEPTHSTENCIL || !fb->zsbuf || ctx->blitting ||
       zink_resource(fb->zsbuf->texture)->format != VK_FORMAT_D24_UNORM_S8_UINT)
      return false;
   if (!ctx->in_rp && zink_fb_clear_enabled(ctx, PIPE_MAX_COLOR_BUFS))
      return false;
   zink_blit_begin(ctx, ZINK_BLIT_SAVE_FS | ZINK_BLIT_SAVE_FS_CONST_BUF);
   util_blitter_clear(ctx->blitter, fb->width, fb->height, util_framebuffer_get_num_layers(fb), bits, &none, depth, stencil,
                      fb->zsbuf->texture->nr_samples > 1);
   return true;
}
