static inline bool
mw_fb_fits(const struct pipe_framebuffer_state *fb, const struct pipe_surface *s)
{
   bool some = false;
   for (unsigned i = 0; i <= fb->nr_cbufs; i++) {
      const struct pipe_surface *o = i == fb->nr_cbufs ? fb->zsbuf : fb->cbufs[i];
      if (!o)
         continue;
      some = true;
      if (o->width != s->width || o->height != s->height || o->texture->nr_samples != s->texture->nr_samples ||
          o->u.tex.last_layer - o->u.tex.first_layer != s->u.tex.last_layer - s->u.tex.first_layer)
         return false;
   }
   return some && fb->width == s->width && fb->height == s->height;
}

static inline void
mw_fb_set(Device *dev)
{
   dev->pipe->set_framebuffer_state(dev->pipe, &dev->fb);
   dev->mw_cur = dev->fb;
   dev->mw_ahead = false;
}

static inline void
mw_fb_settle(Device *dev)
{
   if (dev->mw_ahead)
      mw_fb_set(dev);
}

static inline void
mw_fb_bind(Device *dev)
{
   const struct pipe_framebuffer_state *a = &dev->fb, *b = &dev->mw_cur;
   if (dev->mw_ahead && a->nr_cbufs == b->nr_cbufs && a->zsbuf == b->zsbuf && a->width == b->width && a->height == b->height &&
       !memcmp(a->cbufs, b->cbufs, a->nr_cbufs * sizeof(a->cbufs[0])))
      dev->mw_ahead = false;
   else
      mw_fb_set(dev);
}

static inline bool
mw_clear_bound(Device *dev, struct pipe_surface *s, unsigned bits, const union pipe_color_union *color, double depth, unsigned stencil)
{
   struct pipe_context *pipe = dev->pipe;
   static const union pipe_color_union none = {};
   static const char *sw = getenv("MW_CLEARS");
   static const bool off = mw_in_dwm() || (sw && *sw == '0');
   if (off || !s || !s->texture || (s->texture->target != PIPE_TEXTURE_2D && s->texture->target != PIPE_TEXTURE_2D_ARRAY &&
       s->texture->target != PIPE_TEXTURE_RECT))
      return false;
   for (int round = 0; round < 2; round++) {
      struct pipe_framebuffer_state *cur = &dev->mw_cur;
      if (mw_fb_fits(cur, s)) {
         if (bits && cur->zsbuf == s) {
            pipe->clear(pipe, bits, NULL, &none, depth, stencil);
            return true;
         }
         for (unsigned i = 0; !bits && i < cur->nr_cbufs; i++)
            if (cur->cbufs[i] == s) {
               pipe->clear(pipe, PIPE_CLEAR_COLOR0 << i, NULL, color, 0, 0);
               return true;
            }
      }
      if (round || !dev->mw_ahead)
         break;
      bool own = bits && dev->fb.zsbuf == s;
      for (unsigned i = 0; !bits && i < dev->fb.nr_cbufs; i++)
         own |= dev->fb.cbufs[i] == s;
      if (!own || !mw_fb_fits(&dev->fb, s))
         break;
      mw_fb_set(dev);
   }
   struct pipe_framebuffer_state fb;
   memset(&fb, 0, sizeof fb);
   if (dev->mw_ahead && mw_fb_fits(&dev->mw_cur, s)) {
      bool twice = bits ? dev->mw_cur.zsbuf != NULL : dev->mw_cur.nr_cbufs >= 8;
      for (unsigned i = 0; i < dev->mw_cur.nr_cbufs; i++)
         twice |= dev->mw_cur.cbufs[i] && dev->mw_cur.cbufs[i]->texture == s->texture;
      if (!twice)
         fb = dev->mw_cur;
   }
   if (bits)
      fb.zsbuf = s;
   else
      fb.cbufs[fb.nr_cbufs++] = s;
   fb.width = s->width;
   fb.height = s->height;
   pipe->set_framebuffer_state(pipe, &fb);
   dev->mw_cur = fb;
   dev->mw_ahead = true;
   pipe->clear(pipe, bits ? bits : PIPE_CLEAR_COLOR0 << (fb.nr_cbufs - 1), NULL, bits ? &none : color, depth, stencil);
   return true;
}
