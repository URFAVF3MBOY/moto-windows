#define MW_POOL_MAX   512
#define MW_POOL_BYTES (64ull << 20)

static bool
mw_pool_on(void)
{
   static int on = -1;
   if (on < 0)
      on = getenv("MW_NO_BUFPOOL") == NULL;
   return on;
}

static bool
mw_pool_wants(const struct pipe_resource *templ, const void *whandle, int modifiers_count, const void *loader_private,
              const void *user_mem)
{
   return templ->target == PIPE_BUFFER && !whandle && !modifiers_count && !loader_private && !user_mem && !templ->next &&
          !(templ->bind & (PIPE_BIND_SHARED | PIPE_BIND_SCANOUT | ZINK_BIND_DESCRIPTOR)) &&
          !(templ->flags & PIPE_RESOURCE_FLAG_SPARSE) && !(zink_debug & ZINK_DEBUG_MEM) && mw_pool_on();
}

static unsigned
mw_pool_width(const struct pipe_resource *templ)
{
   unsigned w = templ->width0;
   if (templ->usage != PIPE_USAGE_STAGING || w > (1u << 30))
      return w;
   if (w <= 4096)
      return align(w, 256);
   return align(w, util_next_power_of_two(w) / 16);
}

static struct zink_resource_object *
mw_pool_get(struct zink_screen *screen, const struct pipe_resource *templ)
{
   struct zink_resource_object *obj = NULL;
   simple_mtx_lock(&screen->mw_pool_lock);
   if (screen->mw_pool.next) {
      list_for_each_entry_safe(struct zink_resource_object, o, &screen->mw_pool, mw_link) {
         if (o->mw_width != templ->width0 || o->mw_bind != templ->bind || o->mw_usage != templ->usage ||
             o->mw_flags != templ->flags)
            continue;
         if (!zink_screen_usage_check_completion(screen, o->bo->reads.u) ||
             !zink_screen_usage_check_completion(screen, o->bo->writes.u))
            continue;
         list_del(&o->mw_link);
         screen->mw_pool_count--;
         screen->mw_pool_bytes -= o->mw_width;
         obj = o;
         break;
      }
   }
   simple_mtx_unlock(&screen->mw_pool_lock);
   if (!obj)
      return NULL;

   obj->bo->reads.u = obj->bo->writes.u = NULL;
   obj->bo->reads.submit_count = obj->bo->writes.submit_count = 0;
   obj->access_stage = obj->unordered_access_stage = 0;
   obj->access = obj->unordered_access = obj->last_write = 0;
   obj->ordered_access_is_copied = false;
   obj->unordered_read = obj->unordered_write = obj->unsync_access = true;
   obj->copies_valid = obj->copies_need_reset = false;
   for (unsigned i = 0; i < ARRAY_SIZE(obj->copies); i++)
      util_dynarray_clear(&obj->copies[i]);
   obj->view_prune_count = obj->view_prune_timeline = 0;
   pipe_reference_init(&obj->reference, 1);
   return obj;
}

static bool
mw_pool_put(struct zink_screen *screen, struct zink_resource_object *obj)
{
   if (!obj->mw_pooled || obj->mw_width > MW_POOL_BYTES / 4)
      return false;
   while (util_dynarray_contains(&obj->views, VkBufferView))
      VKSCR(DestroyBufferView)(screen->dev, util_dynarray_pop(&obj->views, VkBufferView), NULL);

   struct list_head out;
   list_inithead(&out);
   simple_mtx_lock(&screen->mw_pool_lock);
   if (screen->mw_pool_closed) {
      simple_mtx_unlock(&screen->mw_pool_lock);
      return false;
   }
   if (!screen->mw_pool.next)
      list_inithead(&screen->mw_pool);
   list_addtail(&obj->mw_link, &screen->mw_pool);
   screen->mw_pool_count++;
   screen->mw_pool_bytes += obj->mw_width;
   while (screen->mw_pool_count > MW_POOL_MAX || screen->mw_pool_bytes > MW_POOL_BYTES) {
      struct zink_resource_object *o = list_first_entry(&screen->mw_pool, struct zink_resource_object, mw_link);
      list_del(&o->mw_link);
      screen->mw_pool_count--;
      screen->mw_pool_bytes -= o->mw_width;
      o->mw_pooled = false;
      list_addtail(&o->mw_link, &out);
   }
   simple_mtx_unlock(&screen->mw_pool_lock);
   list_for_each_entry_safe(struct zink_resource_object, o, &out, mw_link)
      zink_destroy_resource_object(screen, o);
   return true;
}

void
mw_pool_fini(struct zink_screen *screen)
{
   simple_mtx_lock(&screen->mw_pool_lock);
   screen->mw_pool_closed = true;
   simple_mtx_unlock(&screen->mw_pool_lock);
   if (!screen->mw_pool.next)
      return;
   list_for_each_entry_safe(struct zink_resource_object, o, &screen->mw_pool, mw_link) {
      list_del(&o->mw_link);
      zink_destroy_resource_object(screen, o);
   }
}
