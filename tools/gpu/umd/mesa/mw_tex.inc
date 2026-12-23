/* MwGpuUmd (moto-windows): d3d10umd's old texture opcodes (ST_DEBUG_OLD_TEX_OPS, used because tgsi_to_nir has no
 * SAMPLE*) had two faults that left every anti-aliased glyph empty:
 *  - the combined texture+sampler was named by the D3D sampler slot, so "sample t1, s0" read texture 0;
 *  - the result skipped the resource swizzle, so "sample r0.x, v1, t1.wxyz, s0" (reading an A8 glyph's alpha)
 *    returned red, which is 0 in an A8 texture.
 * Here a sample op names the texture slot, goes to a temporary and is moved to its destination through the resource
 * swizzle. Each shader keeps which D3D sampler each texture slot is sampled with; Shader.cpp binds that sampler at
 * the texture's slot when the shader is bound (mw_tex_map_copy). A texture sampled with two different samplers in
 * one shader keeps the first (logged). SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "util/simple_mtx.h"

static struct ureg_src
mw_tex_sampler(struct Shader_xlate *sx, struct ureg_program *ureg, const struct Shader_opcode *op,
               struct ureg_src original)
{
   unsigned res = op->src[1].base.index[0].imm, samp = op->src[2].base.index[0].imm;
   if (res >= SHADER_MAX_SAMPLERS || res >= MW_TEX_SLOTS)
      return original;
   if (!sx->mw_tex_samp[res])
      sx->mw_tex_samp[res] = (unsigned char)(samp + 1);
   else if (sx->mw_tex_samp[res] != samp + 1)
      sx->mw_tex_conflict = 1;
   if (ureg_src_is_undef(sx->samplers[res]))
      sx->samplers[res] = ureg_DECL_sampler(ureg, res);
   return sx->samplers[res];
}

static void
mw_tex_log(const struct Shader_opcode *op, unsigned tgsi_op)
{
   static int n, on = -1;
   if (on < 0) { FILE *t = fopen("C:\\mwgpu\\tex.log", "rb"); on = t != NULL; if (t) fclose(t); }
   if (!on || n++ >= 400) return;
   FILE *f = fopen("C:\\mwgpu\\tex.log", "a");
   if (!f) return;
   fprintf(f, "d3d op %u -> tgsi %u: t%u s%u swizzle %u%u%u%u dst mask %x\n", (unsigned)op->type, tgsi_op, op->src[1].base.index[0].imm, op->src[2].base.index[0].imm,
           op->src[1].swizzle[0], op->src[1].swizzle[1], op->src[1].swizzle[2], op->src[1].swizzle[3],
           (unsigned)op->dst[0].mask);
   fclose(f);
}

static void
mw_tex_swz(struct ureg_program *ureg, const struct Shader_opcode *op, unsigned tgsi_op,
           struct ureg_dst dst, unsigned target, struct ureg_src *src, unsigned nsrc)
{
   mw_tex_log(op, tgsi_op);
   struct ureg_dst tmp = ureg_DECL_temporary(ureg);
   ureg_tex_insn(ureg, (enum tgsi_opcode)tgsi_op, &tmp, 1, (enum tgsi_texture_type)target, TGSI_RETURN_TYPE_UNKNOWN,
                 NULL, 0, src, nsrc);
   ureg_MOV(ureg, dst, ureg_swizzle(ureg_src(tmp), op->src[1].swizzle[0], op->src[1].swizzle[1],
                                    op->src[1].swizzle[2], op->src[1].swizzle[3]));
   ureg_release_temporary(ureg, tmp);
}

static void
mw_tex_emit(struct Shader_xlate *sx, struct ureg_program *ureg, const struct Shader_opcode *op, unsigned tgsi_op,
            struct ureg_dst dst, unsigned target, struct ureg_src *src, unsigned nsrc)
{
   src[nsrc - 1] = mw_tex_sampler(sx, ureg, op, src[nsrc - 1]);
   mw_tex_swz(ureg, op, tgsi_op, dst, target, src, nsrc);
}

#define MW_WIN 7
#define MW_WIN_FLOAT 18
#define MW_WIN_INT 25
static void
mw_txf(struct Shader_xlate *sx, struct ureg_program *ureg, const struct Shader_opcode *op, struct ureg_dst dst,
       unsigned target, struct ureg_src at, struct ureg_src samp)
{
   struct ureg_src s[2] = { at, samp };
   unsigned res = op->src[1].base.index[0].imm;
   bool windows = target == TGSI_TEXTURE_BUFFER && res < MW_WIN_FLOAT;
   for (unsigned i = MW_WIN_FLOAT; i < MW_TEX_SLOTS; i++)
      windows = windows && !sx->mw_declared[i];
   if (!windows) {
      mw_tex_swz(ureg, op, TGSI_OPCODE_TXF, dst, target, s, 2);
      return;
   }
   unsigned rt = sx->mw_ret[res];
   bool isint = rt == TGSI_RETURN_TYPE_UINT || rt == TGSI_RETURN_TYPE_SINT;
   unsigned base = isint ? MW_WIN_INT : MW_WIN_FLOAT;
   if (isint && sx->mw_win_int && sx->mw_win_int != rt)
      base = 0;
   if (isint && !sx->mw_win_int)
      sx->mw_win_int = (unsigned char)rt;
   mw_tex_log(op, TGSI_OPCODE_TXF);
   struct ureg_dst val = ureg_DECL_temporary(ureg), idx = ureg_DECL_temporary(ureg), win = ureg_DECL_temporary(ureg);
   ureg_MOV(ureg, idx, at);
   s[0] = ureg_src(idx);
   ureg_tex_insn(ureg, TGSI_OPCODE_TXF, &val, 1, (enum tgsi_texture_type)target, TGSI_RETURN_TYPE_UNKNOWN, NULL, 0, s, 2);
   if (base) {
      unsigned label = 0;
      struct ureg_dst w = ureg_writemask(win, TGSI_WRITEMASK_X), is = ureg_writemask(win, TGSI_WRITEMASK_Y);
      struct ureg_dst x = ureg_writemask(idx, TGSI_WRITEMASK_X), left = ureg_writemask(win, TGSI_WRITEMASK_Z);
      struct ureg_src ix = ureg_scalar(ureg_src(idx), TGSI_SWIZZLE_X), wx = ureg_scalar(ureg_src(win), TGSI_SWIZZLE_X);
      ureg_USHR(ureg, w, ix, ureg_imm1u(ureg, 16));
      ureg_UADD(ureg, left, ix, ureg_imm1u(ureg, 0));
      ureg_UIF(ureg, wx, &label);
      for (unsigned k = 1; k <= MW_WIN; k++) {
         unsigned slot = base + k - 1;
         if (ureg_src_is_undef(sx->samplers[slot]))
            sx->samplers[slot] = ureg_DECL_sampler(ureg, slot);
         if (!sx->mw_win_decl[slot]) {
            sx->mw_win_decl[slot] = 1;
            ureg_DECL_sampler_view(ureg, slot, (enum tgsi_texture_type)target, (enum tgsi_return_type)rt,
                                   (enum tgsi_return_type)rt, (enum tgsi_return_type)rt, (enum tgsi_return_type)rt);
         }
         ureg_USEQ(ureg, is, wx, ureg_imm1u(ureg, k));
         ureg_UIF(ureg, ureg_scalar(ureg_src(win), TGSI_SWIZZLE_Y), &label);
         ureg_UADD(ureg, x, ureg_scalar(ureg_src(win), TGSI_SWIZZLE_Z), ureg_imm1u(ureg, 0u - (k << 16)));
         s[1] = sx->samplers[slot];
         ureg_tex_insn(ureg, TGSI_OPCODE_TXF, &val, 1, (enum tgsi_texture_type)target, TGSI_RETURN_TYPE_UNKNOWN, NULL, 0, s, 2);
         ureg_ENDIF(ureg);
      }
      ureg_ENDIF(ureg);
   }
   ureg_MOV(ureg, dst, ureg_swizzle(ureg_src(val), op->src[1].swizzle[0], op->src[1].swizzle[1],
                                    op->src[1].swizzle[2], op->src[1].swizzle[3]));
   ureg_release_temporary(ureg, val);
   ureg_release_temporary(ureg, idx);
   ureg_release_temporary(ureg, win);
}

#define MW_TXF(u, dst, target, a, b) mw_txf(&sx, u, &opcode, dst, target, a, b)
#define MW_TEX4(tgsi_op, u, dst, target, a, b) \
   do { struct ureg_src mw_s[2] = { a, b }; mw_tex_emit(&sx, u, &opcode, tgsi_op, dst, target, mw_s, 2); } while (0)
#define MW_TEX6(tgsi_op, u, dst, target, a, b, c, d) \
   do { struct ureg_src mw_s[4] = { a, b, c, d }; mw_tex_emit(&sx, u, &opcode, tgsi_op, dst, target, mw_s, 4); } while (0)

#define MW_TEX_MAPS 8192
static struct { const void *tokens; unsigned char map[MW_TEX_SLOTS]; } mw_tex_maps[MW_TEX_MAPS];
static simple_mtx_t mw_tex_mtx = SIMPLE_MTX_INITIALIZER;
#define MW_TEX_GONE ((const void *)1)

static void
mw_tex_register(const void *tokens, const unsigned char *map, int conflict)
{
   static int told;
   if (!tokens)
      return;
   if (conflict && told++ < 20)
      fprintf(stderr, "MwGpuUmd: a shader samples one texture with two samplers: the first is used\n");
   unsigned h = (unsigned)(((uintptr_t)tokens >> 4) % MW_TEX_MAPS), free = ~0u;
   simple_mtx_lock(&mw_tex_mtx);
   for (unsigned i = 0; i < MW_TEX_MAPS; i++) {
      unsigned k = (h + i) % MW_TEX_MAPS;
      if (mw_tex_maps[k].tokens == tokens) { free = k; break; }
      if (mw_tex_maps[k].tokens == MW_TEX_GONE && free == ~0u) free = k;
      if (!mw_tex_maps[k].tokens) { if (free == ~0u) free = k; break; }
   }
   if (free != ~0u) {
      mw_tex_maps[free].tokens = tokens;
      memcpy(mw_tex_maps[free].map, map, MW_TEX_SLOTS);
   } else if (told++ < 20) {
      fprintf(stderr, "MwGpuUmd: texture/sampler table full\n");
   }
   simple_mtx_unlock(&mw_tex_mtx);
}

static int
mw_tex_find(const void *tokens)
{
   unsigned h = (unsigned)(((uintptr_t)tokens >> 4) % MW_TEX_MAPS);
   for (unsigned i = 0; i < MW_TEX_MAPS; i++) {
      unsigned k = (h + i) % MW_TEX_MAPS;
      if (mw_tex_maps[k].tokens == tokens) return (int)k;
      if (!mw_tex_maps[k].tokens) return -1;
   }
   return -1;
}

void
mw_tex_map_copy(const void *tokens, unsigned char *out)
{
   memset(out, 0, MW_TEX_SLOTS);
   if (!tokens)
      return;
   simple_mtx_lock(&mw_tex_mtx);
   int k = mw_tex_find(tokens);
   if (k >= 0)
      memcpy(out, mw_tex_maps[k].map, MW_TEX_SLOTS);
   simple_mtx_unlock(&mw_tex_mtx);
}

void
mw_tex_forget(const void *tokens)
{
   if (!tokens)
      return;
   simple_mtx_lock(&mw_tex_mtx);
   int k = mw_tex_find(tokens);
   if (k >= 0)
      mw_tex_maps[k].tokens = MW_TEX_GONE;
   simple_mtx_unlock(&mw_tex_mtx);
}
