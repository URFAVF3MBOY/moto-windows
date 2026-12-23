extern unsigned mw_umd_flags(void);

static bool
mw_can_be_readable(struct zink_resource *res)
{
   return res->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && !res->fb_bind_count && !res->image_bind_count[0] && !res->image_bind_count[1];
}

static void
mw_make_readable(struct zink_context *ctx, struct zink_resource *res)
{
   zink_screen(ctx->base.screen)->image_barrier(ctx, res, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                                                VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

static void
mw_copied(struct zink_context *ctx, struct pipe_resource *pres)
{
   for (unsigned i = 0; i < ctx->mw_num_copied; i++)
      if (ctx->mw_copied[i] == pres)
         return;
   if ((mw_umd_flags() & 8) || ctx->mw_num_copied == ARRAY_SIZE(ctx->mw_copied)) {
      mw_make_readable(ctx, zink_resource(pres));
      return;
   }
   ctx->mw_copied[ctx->mw_num_copied] = NULL;
   pipe_resource_reference(&ctx->mw_copied[ctx->mw_num_copied++], pres);
}

static void
mw_copied_readable(struct zink_context *ctx, bool emit)
{
   const unsigned n = ctx->mw_num_copied;
   ctx->mw_num_copied = 0;
   for (unsigned i = 0; i < n; i++) {
      struct zink_resource *res = zink_resource(ctx->mw_copied[i]);
      if (emit && mw_can_be_readable(res))
         mw_make_readable(ctx, res);
      pipe_resource_reference(&ctx->mw_copied[i], NULL);
   }
}

