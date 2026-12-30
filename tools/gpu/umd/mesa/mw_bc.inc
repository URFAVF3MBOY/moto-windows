/* SPDX-License-Identifier: MIT */
#include "util/format/u_format.h"

struct mw_bc { enum pipe_format format; unsigned n; uint8_t *mem[1]; };

static void
mw_bc_make(Resource *r, enum pipe_format was)
{
   r->bc = (struct mw_bc *)calloc(1, sizeof(struct mw_bc) + r->NumSubResources * sizeof(uint8_t *));
   if (r->bc) {
      r->bc->format = util_format_linear(was);
      r->bc->n = r->NumSubResources;
   }
}

static void
mw_bc_free(Resource *r)
{
   if (!r->bc)
      return;
   for (unsigned i = 0; i < r->bc->n; i++)
      free(r->bc->mem[i]);
   free(r->bc);
   r->bc = NULL;
}

static void
mw_bc_put(struct pipe_context *pipe, Resource *r, unsigned level, struct pipe_box box, const uint8_t *src, unsigned pitch,
          unsigned slice)
{
   struct pipe_resource *res = r->resource;
   const enum pipe_format bc = r->bc->format, to = util_format_linear(res->format);
   box.width = MIN2(box.width, (int)u_minify(res->width0, level) - box.x);
   box.height = MIN2(box.height, (int)u_minify(res->height0, level) - box.y);
   if (box.width <= 0 || box.height <= 0 || box.depth <= 0)
      return;
   const unsigned w = align(box.width, 4), size = util_format_get_blocksize(to);
   const bool bytes = to == PIPE_FORMAT_R8G8B8A8_UNORM;
   const unsigned texel = bytes ? 4 : 16;
   uint8_t *row = (uint8_t *)malloc(w * 4 * texel);
   struct pipe_transfer *t = NULL;
   uint8_t *map = row ? (uint8_t *)pipe->texture_map(pipe, res, level, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE, &box, &t) : NULL;
   if (map) {
      for (int z = 0; z < box.depth; z++) {
         for (int y = 0; y < box.height; y += 4) {
            const uint8_t *s = src + z * slice + y / 4 * pitch;
            if (bytes)
               util_format_unpack_rgba_8unorm_rect(bc, row, w * 4, s, pitch, w, 4);
            else
               util_format_unpack_rgba_rect(bc, row, w * 16, s, pitch, w, 4);
            for (int k = 0; k < 4 && y + k < box.height; k++) {
               uint8_t *d = map + z * t->layer_stride + (y + k) * t->stride;
               if (bytes)
                  memcpy(d, row + k * w * 4, box.width * size);
               else
                  util_format_pack_rgba(to, d, row + k * w * 16, box.width);
            }
         }
      }
      pipe_texture_unmap(pipe, t);
   }
   free(row);
}

static void
mw_bc_sizes(Resource *r, unsigned sub, unsigned *level, struct pipe_box *box, unsigned *pitch, unsigned *slice)
{
   subResourceBox(r->resource, sub, level, box);
   *pitch = DIV_ROUND_UP(box->width, 4) * util_format_get_blocksize(r->bc->format);
   *slice = *pitch * DIV_ROUND_UP(box->height, 4);
}

static bool
mw_bc_map(Resource *r, unsigned sub, D3D10DDI_MAPPED_SUBRESOURCE *out)
{
   unsigned level, pitch, slice;
   struct pipe_box box;
   mw_bc_sizes(r, sub, &level, &box, &pitch, &slice);
   if (!r->bc->mem[sub])
      r->bc->mem[sub] = (uint8_t *)calloc(box.depth, slice);
   out->pData = r->bc->mem[sub];
   out->RowPitch = pitch;
   out->DepthPitch = slice;
   return out->pData != NULL;
}

static void
mw_bc_unmap(struct pipe_context *pipe, Resource *r, unsigned sub)
{
   unsigned level, pitch, slice;
   struct pipe_box box;
   mw_bc_sizes(r, sub, &level, &box, &pitch, &slice);
   if (r->bc->mem[sub])
      mw_bc_put(pipe, r, level, box, r->bc->mem[sub], pitch, slice);
}

static void
mw_bc_clip(Resource *r, unsigned level, struct pipe_box *b)
{
   if (!r->bc)
      return;
   b->width = MIN2(b->width, (int)u_minify(r->resource->width0, level) - b->x);
   b->height = MIN2(b->height, (int)u_minify(r->resource->height0, level) - b->y);
}
