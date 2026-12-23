/* SPDX-License-Identifier: MIT */
struct mw_signal_job {
   int (*signal)(int, uint64_t);
   int id;
   uint64_t value;
};

static void
mw_signal_run(void *data, void *gdata, int thread_index)
{
   struct mw_signal_job *j = data;
   j->signal(j->id, j->value);
   free(j);
}

void mw_flush_flip(struct pipe_context *pctx, struct pipe_fence_handle **pfence, int (*signal)(int, uint64_t), int id, uint64_t value);
void
mw_flush_flip(struct pipe_context *pctx, struct pipe_fence_handle **pfence, int (*signal)(int, uint64_t), int id, uint64_t value)
{
   struct zink_context *ctx = zink_context(pctx);
   ctx->mw_signal = signal;
   ctx->mw_signal_id = id;
   ctx->mw_signal_value = value;
   zink_flush(pctx, pfence, PIPE_FLUSH_ASYNC);
   struct zink_screen *screen = zink_screen(pctx->screen);
   if (screen->device_lost) {
      ctx->mw_signal = NULL;
      signal(id, value);
   } else if (ctx->mw_signal) {
      struct mw_signal_job *j = screen->threaded_submit ? malloc(sizeof(*j)) : NULL;
      ctx->mw_signal = NULL;
      if (j) {
         j->signal = signal;
         j->id = id;
         j->value = value;
         util_queue_add_job(&screen->flush_queue, j, NULL, mw_signal_run, NULL, 0);
      } else {
         if (ctx->last_batch_state)
            sync_flush(ctx, ctx->last_batch_state);
         signal(id, value);
      }
   }
}

void mw_fence_submitted(struct pipe_fence_handle *pfence);
void
mw_fence_submitted(struct pipe_fence_handle *pfence)
{
   struct zink_tc_fence *mfence = zink_tc_fence(pfence);
   if (mfence && mfence->fence)
      util_queue_fence_wait(&zink_batch_state(mfence->fence)->flush_completed);
}
