#define MW_PART_DRAWS 8
static bool
mw_part_full(struct zink_context *ctx)
{
   return ctx->work_count >= MW_PART_DRAWS;
}
