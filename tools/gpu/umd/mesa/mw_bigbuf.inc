/* MwGpuUmd (moto-windows): buffer views longer than the GPU can address (65536 elements): further views of 65536
 * elements each, bound at slots the shaders' buffer loads look in (mw_txf in mw_tex.inc has the why and the same
 * numbers). SPDX-License-Identifier: MIT */
#define MW_WIN_ELEMENTS 65536u
#define MW_WIN_FLOAT 18
#define MW_WIN_INT 25

static void
mw_big_create(struct pipe_context *pipe, ShaderResourceView *v, struct pipe_resource *res, const struct pipe_sampler_view *desc)
{
   memset(v->mw_win, 0, sizeof(v->mw_win));
   v->mw_int = false;
   if (!res || res->target != PIPE_BUFFER)
      return;
   const unsigned bs = util_format_get_blocksize(desc->format), step = MW_WIN_ELEMENTS * bs;
   unsigned size = desc->u.buf.size;
   if (desc->u.buf.offset >= res->width0)
      return;
   size = MIN2(size, res->width0 - desc->u.buf.offset);
   v->mw_int = util_format_is_pure_integer(desc->format);
   for (unsigned k = 0; k < MW_WIN && size > (k + 1) * step; k++) {
      struct pipe_sampler_view d = *desc;
      d.u.buf.offset += (k + 1) * step;
      d.u.buf.size = MIN2(size - (k + 1) * step, step);
      v->mw_win[k] = pipe->create_sampler_view(pipe, res, &d);
   }
   static int told;
   if (size > (MW_WIN + 1) * step && told++ < 10)
      fprintf(stderr, "MwGpuUmd: a buffer view of %u elements: only the first %u can be read\n", size / bs, (MW_WIN + 1) * MW_WIN_ELEMENTS);
}

static void
mw_big_destroy(Device *dev, ShaderResourceView *v)
{
   for (unsigned st = 0; st < PIPE_SHADER_TYPES; st++)
      for (unsigned i = 0; i < 32; i++)
         if (dev->mw_big[st][i] == v)
            dev->mw_big[st][i] = NULL;
   for (unsigned k = 0; k < MW_WIN; k++)
      pipe_sampler_view_reference(&v->mw_win[k], NULL);
}

static struct pipe_sampler_view **
mw_big_views(Device *dev, enum pipe_shader_type st, UINT offset, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *views,
             struct pipe_sampler_view **out)
{
   for (UINT i = 0; i < n && offset + i < MW_WIN_FLOAT; i++) {
      ShaderResourceView *v = CastShaderResourceView(views[i]);
      dev->mw_big[st][offset + i] = v && v->mw_win[0] ? v : NULL;
   }
   memcpy(out, dev->sampler_views[st], PIPE_MAX_SAMPLERS * sizeof(*out));
   for (unsigned i = 0; i < MW_WIN_FLOAT; i++) {
      ShaderResourceView *v = dev->mw_big[st][i];
      for (unsigned k = 0; v && k < MW_WIN; k++) {
         struct pipe_sampler_view **slot = &out[(v->mw_int ? MW_WIN_INT : MW_WIN_FLOAT) + k];
         if (!*slot)
            *slot = v->mw_win[k];
      }
   }
   return out;
}
