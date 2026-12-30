/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "tgsi/tgsi_from_mesa.h"
#include "util/ralloc.h"
#include "mw_sm5.h"

enum {
   O_ADD = 0, O_AND, O_BREAK, O_BREAKC, O_CALL, O_CALLC, O_CASE, O_CONTINUE, O_CONTINUEC, O_CUT, O_DEFAULT, O_DERIV_RTX,
   O_DERIV_RTY, O_DISCARD, O_DIV, O_DP2, O_DP3, O_DP4, O_ELSE, O_EMIT, O_EMITTHENCUT, O_ENDIF, O_ENDLOOP, O_ENDSWITCH,
   O_EQ, O_EXP, O_FRC, O_FTOI, O_FTOU, O_GE, O_IADD, O_IF, O_IEQ, O_IGE, O_ILT, O_IMAD, O_IMAX, O_IMIN, O_IMUL, O_INE,
   O_INEG, O_ISHL, O_ISHR, O_ITOF, O_LABEL, O_LD, O_LD_MS, O_LOG, O_LOOP, O_LT, O_MAD, O_MIN, O_MAX, O_CUSTOMDATA, O_MOV,
   O_MOVC, O_MUL, O_NE, O_NOP, O_NOT, O_OR, O_RESINFO, O_RET, O_RETC, O_ROUND_NE, O_ROUND_NI, O_ROUND_PI, O_ROUND_Z,
   O_RSQ, O_SAMPLE, O_SAMPLE_C, O_SAMPLE_C_LZ, O_SAMPLE_L, O_SAMPLE_D, O_SAMPLE_B, O_SQRT, O_SWITCH, O_SINCOS, O_UDIV,
   O_ULT, O_UGE, O_UMUL, O_UMAD, O_UMAX, O_UMIN, O_USHR, O_UTOF, O_XOR, D_RESOURCE, D_CONSTANT_BUFFER, D_SAMPLER,
   D_INDEX_RANGE, D_GS_OUTPUT_TOPOLOGY, D_GS_INPUT_PRIMITIVE, D_MAX_OUTPUT_VERTEX_COUNT, D_INPUT, D_INPUT_SGV,
   D_INPUT_SIV, D_INPUT_PS, D_INPUT_PS_SGV, D_INPUT_PS_SIV, D_OUTPUT, D_OUTPUT_SGV, D_OUTPUT_SIV, D_TEMPS,
   D_INDEXABLE_TEMP, D_GLOBAL_FLAGS, O_LOD = 108, O_GATHER4, O_SAMPLE_POS, O_SAMPLE_INFO, O_HS_DECLS = 113,
   O_HS_CONTROL_POINT_PHASE, O_HS_FORK_PHASE, O_HS_JOIN_PHASE, O_EMIT_STREAM, O_CUT_STREAM, O_EMITTHENCUT_STREAM,
   O_INTERFACE_CALL, O_BUFINFO, O_DERIV_RTX_COARSE, O_DERIV_RTX_FINE, O_DERIV_RTY_COARSE, O_DERIV_RTY_FINE, O_GATHER4_C,
   O_GATHER4_PO, O_GATHER4_PO_C, O_RCP, O_F32TOF16, O_F16TOF32, O_UADDC, O_USUBB, O_COUNTBITS, O_FIRSTBIT_HI,
   O_FIRSTBIT_LO, O_FIRSTBIT_SHI, O_UBFE, O_IBFE, O_BFI, O_BFREV, O_SWAPC, D_STREAM, D_FUNCTION_BODY, D_FUNCTION_TABLE,
   D_INTERFACE, D_INPUT_CONTROL_POINT_COUNT, D_OUTPUT_CONTROL_POINT_COUNT, D_TESS_DOMAIN, D_TESS_PARTITIONING,
   D_TESS_OUTPUT_PRIMITIVE, D_HS_MAX_TESSFACTOR, D_HS_FORK_INSTANCES, D_HS_JOIN_INSTANCES, D_THREAD_GROUP, D_UAV_TYPED,
   D_UAV_RAW, D_UAV_STRUCTURED, D_TGSM_RAW, D_TGSM_STRUCTURED, D_RESOURCE_RAW, D_RESOURCE_STRUCTURED, O_LD_UAV_TYPED,
   O_STORE_UAV_TYPED, O_LD_RAW, O_STORE_RAW, O_LD_STRUCTURED, O_STORE_STRUCTURED, O_ATOMIC_AND, O_ATOMIC_OR,
   O_ATOMIC_XOR, O_ATOMIC_CMP_STORE, O_ATOMIC_IADD, O_ATOMIC_IMAX, O_ATOMIC_IMIN, O_ATOMIC_UMAX, O_ATOMIC_UMIN,
   O_IMM_ALLOC, O_IMM_CONSUME, O_IMM_IADD, O_IMM_AND, O_IMM_OR, O_IMM_XOR, O_IMM_EXCH, O_IMM_CMP_EXCH, O_IMM_IMAX,
   O_IMM_IMIN, O_IMM_UMAX, O_IMM_UMIN, O_SYNC, O_EVAL_SNAPPED = 203, O_EVAL_SAMPLE_INDEX, O_EVAL_CENTROID,
   D_GS_INSTANCE_COUNT, O_ABORT, O_DEBUG_BREAK, O_MSAD = 213,
};
static_assert(O_CUSTOMDATA == 53 && D_GLOBAL_FLAGS == 106 && O_SYNC == 190 && O_SWAPC == 142 && D_THREAD_GROUP == 155, "");

enum {
   T_TEMP, T_INPUT, T_OUTPUT, T_INDEXABLE, T_IMM32, T_IMM64, T_SAMPLER, T_RESOURCE, T_CB, T_ICB, T_LABEL, T_PRIMITIVEID,
   T_DEPTH, T_NULL, T_RASTERIZER, T_COVERAGE, T_STREAM, T_CP_ID = 22, T_FORK_ID, T_JOIN_ID, T_IN_CP, T_OUT_CP, T_PATCH,
   T_DOMAIN, T_THIS, T_UAV, T_TGSM, T_THREAD_ID, T_GROUP_ID, T_LOCAL_ID, T_COVERAGE_IN, T_LOCAL_INDEX, T_GS_INSTANCE,
   T_DEPTH_GE, T_DEPTH_LE, T_CYCLES, T_STENCIL, T_INNER_COVERAGE,
};

enum { SV_POSITION = 1, SV_CLIP, SV_CULL, SV_LAYER, SV_VIEWPORT, SV_VERTEX, SV_PRIMITIVE, SV_INSTANCE, SV_FRONT, SV_SAMPLE,
       SV_QUAD_EDGE = 11, SV_QUAD_IN = 15, SV_TRI_EDGE = 17, SV_TRI_IN = 20, SV_LINE_DETAIL, SV_LINE_DENSITY };

enum { K_NONE, K_TYPED, K_RAW, K_STRUCT };

struct opnd {
   uint8_t type, nc, mode, mask, swz[4], ndim;
   bool neg, abs;
   struct { uint32_t imm; struct opnd *rel; } ix[3];
   uint32_t imm[4];
};

struct ins {
   unsigned op, tok, n;
   int off[3];
   bool has_off;
   const uint32_t *raw, *end;
   struct opnd o[8];
};

struct view { uint8_t kind, dim, base, slot, counter; uint32_t stride, start; bool has_slot, has_counter; nir_variable *img; };

struct ctl { uint8_t kind; nir_if *nif; nir_loop *loop; nir_def *sel; nir_variable *hit, *cont; bool open, label; const uint32_t *at; };
enum { C_IF, C_LOOP, C_SWITCH };

struct phase { uint8_t op; const uint32_t *at, *end; unsigned count; };

struct tr {
   nir_builder b;
   nir_shader *s;
   const struct mw_sm5_in *in;
   struct mw_sm5_map *map;
   gl_shader_stage stage;
   const uint32_t *end;
   nir_variable *tmp[4096], *outv[32], *pcv[32], *inv[32], *in2[33], *out2[33];
   nir_def *ins_[32];
   uint8_t in_sv[32], out_sv[32];
   uint32_t out_decl, max_verts;
   struct { nir_variable *var; unsigned size, scratch; bool rel; } x[256];
   struct view srv[128], uav[64], gsm[64];
   nir_variable *texv[32], *odepth, *omask, *ostencil;
   struct { uint8_t r, c; } clip[8], cull[8];
   unsigned nclip, ncull;
   struct { uint8_t name, r, c; } fac[16];
   unsigned nfac;
   struct { uint8_t lo, hi; } range_in[32], range_out[32];
   struct ctl ctl[64];
   unsigned depth, dead;
   const uint32_t *label[256];
   unsigned calls, base;
   bool is_dead, has_ret, patch_phase, position_in, topology_point;
   unsigned phase_op, inst;
   float max_factor;
   uint8_t domain;
   unsigned layer_r, layer_c, view_r, view_c;
   bool has_layer, has_view;
};

static void
say(struct tr *t, const char *f, ...)
{
   char s[200];
   va_list a;
   va_start(a, f);
   vsnprintf(s, sizeof s, f, a);
   va_end(a);
   if (t->in->log)
      t->in->log(s);
}

static const uint32_t *
read_op(struct tr *t, const uint32_t *p, const uint32_t *end, struct opnd *o)
{
   memset(o, 0, sizeof *o);
   if (p >= end)
      return end;
   const uint32_t w = *p++;
   o->type = (w >> 12) & 0xff;
   o->nc = (w & 3) == 2 ? 4 : (w & 3) == 1 ? 1 : 0;
   o->mode = (w >> 2) & 3;
   o->mask = 0xf;
   for (unsigned i = 0; i < 4; i++)
      o->swz[i] = i;
   if (o->nc == 4) {
      if (o->mode == 0)
         o->mask = (w >> 4) & 0xf;
      for (unsigned i = 0; i < 4 && o->mode; i++)
         o->swz[i] = o->mode == 1 ? (w >> (4 + 2 * i)) & 3 : (w >> 4) & 3;
   } else if (o->nc == 1) {
      o->mask = 1;
      memset(o->swz, 0, 4);
   }
   o->ndim = (w >> 20) & 3;
   for (uint32_t e = w; e >> 31 && p < end;) {
      e = *p++;
      if ((e & 0x3f) == 1) {
         o->neg = (e >> 6) & 1;
         o->abs = (e >> 7) & 1;
      }
   }
   if (o->type == T_IMM32) {
      const unsigned n = o->nc == 4 ? 4 : 1;
      for (unsigned i = 0; i < 4; i++)
         o->imm[i] = p + (n == 4 ? i : 0) < end ? p[n == 4 ? i : 0] : 0;
      for (unsigned i = 0; i < 4; i++)
         o->swz[i] = i;
      return p + n;
   }
   if (o->type == T_IMM64)
      return p + (o->nc == 4 ? 4 : 2);
   for (unsigned d = 0; d < o->ndim; d++) {
      const unsigned r = (w >> (22 + 3 * d)) & 7;
      if (r == 1 || r == 4)
         p++;
      if (r != 2 && p < end)
         o->ix[d].imm = *p++;
      if (r >= 2) {
         o->ix[d].rel = rzalloc(t->s, struct opnd);
         p = read_op(t, p, end, o->ix[d].rel);
      }
   }
   return p;
}

static bool
is_dcl(unsigned op)
{
   return (op >= D_RESOURCE && op <= D_GLOBAL_FLAGS) || (op >= D_STREAM && op <= D_RESOURCE_STRUCTURED) ||
          op == D_GS_INSTANCE_COUNT || op == O_HS_DECLS;
}

static const uint32_t *
read_ins(struct tr *t, const uint32_t *p, struct ins *i)
{
   memset(i, 0, offsetof(struct ins, o));
   i->tok = *p;
   i->op = *p & 0x7ff;
   if (i->op == O_CUSTOMDATA) {
      const uint32_t n = p + 1 < t->end ? p[1] : 0;
      i->raw = p + 2;
      i->end = n < 2 || n > (size_t)(t->end - p) ? t->end : p + n;
      return i->end;
   }
   unsigned len = (*p >> 24) & 0x7f;
   if (!len)
      len = 1;
   const uint32_t *end = len > (size_t)(t->end - p) ? t->end : p + len;
   uint32_t e = *p++;
   while (e >> 31 && p < end) {
      e = *p++;
      if ((e & 0x3f) == 1) {
         for (unsigned k = 0; k < 3; k++) {
            i->off[k] = (int)((e >> (9 + 4 * k)) & 0xf);
            if (i->off[k] > 7)
               i->off[k] -= 16;
            i->has_off |= i->off[k] != 0;
         }
      }
   }
   i->raw = p;
   i->end = end;
   const bool dcl = is_dcl(i->op);
   const unsigned most = !dcl ? 8 : i->op == D_CONSTANT_BUFFER || i->op == D_INDEX_RANGE || i->op == D_RESOURCE ||
      i->op == D_SAMPLER || (i->op >= D_INPUT && i->op <= D_OUTPUT_SIV) ||
      (i->op >= D_UAV_TYPED && i->op <= D_RESOURCE_STRUCTURED) || i->op == D_STREAM ? 1 : 0;
   while (p < end && i->n < most)
      p = read_op(t, p, end, &i->o[i->n++]);
   if (dcl)
      i->raw = p;
   return end;
}

static nir_def *fetch(struct tr *t, const struct opnd *o, bool fp);

static nir_def *
index_of(struct tr *t, const struct opnd *o, unsigned d)
{
   nir_builder *b = &t->b;
   nir_def *r = nir_imm_int(b, o->ix[d].imm);
   if (o->ix[d].rel)
      r = nir_iadd(b, nir_channel(b, fetch(t, o->ix[d].rel, false), 0), r);
   return r;
}

static nir_variable *
local(struct tr *t, nir_variable **v, const char *name)
{
   if (!*v)
      *v = nir_local_variable_create(t->b.impl, glsl_vec4_type(), name);
   return *v;
}

static nir_def *zero4(struct tr *t) { return nir_imm_ivec4(&t->b, 0, 0, 0, 0); }

static nir_def *
ladder(struct tr *t, const struct opnd *o, unsigned d, unsigned lo, unsigned hi, nir_def *(*get)(struct tr *, unsigned, void *),
       void *data)
{
   nir_builder *b = &t->b;
   nir_def *ix = index_of(t, o, d), *r = get(t, lo, data);
   for (unsigned i = lo + 1; i <= hi; i++)
      r = nir_bcsel(b, nir_ieq_imm(b, ix, i), get(t, i, data), r);
   return r;
}

static nir_def *get_in(struct tr *t, unsigned r, void *d) { return r < 32 && t->ins_[r] ? t->ins_[r] : zero4(t); }
static nir_def *get_out(struct tr *t, unsigned r, void *d) { return nir_load_var(&t->b, local(t, &t->outv[r & 31], "o")); }
static nir_def *get_pc(struct tr *t, unsigned r, void *d) { return nir_load_var(&t->b, local(t, &t->pcv[r & 31], "pc")); }

static unsigned
sv_in(const struct mw_sig *s, unsigned n, unsigned reg)
{
   for (unsigned i = 0; i < n; i++)
      if (s[i].reg == reg && s[i].sv)
         return s[i].sv;
   return 0;
}

static unsigned
type_in(const struct mw_sig *s, unsigned n, unsigned reg)
{
   for (unsigned i = 0; i < n; i++)
      if (s[i].reg == reg && s[i].type)
         return s[i].type;
   return 3;
}

static const struct glsl_type *
vec4_of(unsigned type)
{
   return type == 1 ? glsl_uvec4_type() : type == 2 ? glsl_ivec4_type() : glsl_vec4_type();
}

static nir_variable *
io2(struct tr *t, bool out, unsigned reg)
{
   const bool pos = out ? t->out_sv[reg & 31] == SV_POSITION || sv_in(t->in->out, t->in->nout, reg) == SV_POSITION
                        : t->in_sv[reg & 31] == SV_POSITION || sv_in(t->in->in, t->in->nin, reg) == SV_POSITION;
   nir_variable **v = &(out ? t->out2 : t->in2)[pos ? 32 : reg & 31];
   if (!*v) {
      const unsigned n = out ? t->s->info.tess.tcs_vertices_out
                             : t->stage == MESA_SHADER_GEOMETRY ? t->s->info.gs.vertices_in : 32;
      *v = nir_variable_create(t->s, out ? nir_var_shader_out : nir_var_shader_in, glsl_array_type(glsl_vec4_type(), n, 0),
                               ralloc_asprintf(t->s, "%s%u", out ? "vo" : "vi", reg));
      (*v)->data.location = pos ? VARYING_SLOT_POS : VARYING_SLOT_VAR0 + (reg & 31);
      (*v)->data.driver_location = pos ? 32 : reg & 31;
   }
   return *v;
}

struct vtx { nir_def *v; bool out; };
static nir_def *
get_vtx(struct tr *t, unsigned r, void *d)
{
   const struct vtx *v = d;
   return nir_load_array_var(&t->b, io2(t, v->out, r), v->v);
}

static nir_def *
from_cb(struct tr *t, unsigned slot, nir_def *reg)
{
   nir_builder *b = &t->b;
   t->map->cbs |= 1u << slot;
   return nir_load_ubo(b, 4, 32, nir_imm_int(b, slot), nir_ishl_imm(b, reg, 4), .align_mul = 16, .range = 0x10000);
}

static nir_def *
raw(struct tr *t, const struct opnd *o)
{
   nir_builder *b = &t->b;
   const unsigned r0 = o->ix[0].imm;
   switch (o->type) {
   case T_TEMP:
      return nir_load_var(b, local(t, &t->tmp[r0 & 4095], "r"));
   case T_INDEXABLE: {
      const unsigned x = r0 & 255;
      if (t->x[x].rel)
         return nir_load_scratch(b, 4, 32, nir_iadd_imm(b, nir_ishl_imm(b, index_of(t, o, 1), 4), t->x[x].scratch), .align_mul = 4);
      if (!t->x[x].var || o->ix[1].imm >= t->x[x].size)
         return zero4(t);
      return nir_load_array_var_imm(b, t->x[x].var, o->ix[1].imm);
   }
   case T_IMM32:
      return nir_imm_ivec4(b, o->imm[0], o->imm[1], o->imm[2], o->imm[3]);
   case T_CB:
      return from_cb(t, r0 & 15, index_of(t, o, o->ndim > 1 ? 1 : 0));
   case T_ICB:
      if (!o->ix[0].rel) {
         uint32_t v[4] = { 0 };
         for (unsigned i = 0; i < 4 && r0 * 4 + i < t->map->icb_dwords; i++)
            v[i] = t->map->icb[r0 * 4 + i];
         return nir_imm_ivec4(b, v[0], v[1], v[2], v[3]);
      }
      return from_cb(t, MW_ICB_SLOT, index_of(t, o, 0));
   case T_INPUT:
   case T_IN_CP:
   case T_OUT_CP:
      if (o->ndim == 2) {
         struct vtx v = { index_of(t, o, 0), o->type == T_OUT_CP };
         const unsigned r = o->ix[1].imm & 31;
         return o->ix[1].rel ? ladder(t, o, 1, t->range_in[r].lo, t->range_in[r].hi, get_vtx, &v) : get_vtx(t, r, &v);
      }
      return o->ix[0].rel ? ladder(t, o, 0, t->range_in[r0 & 31].lo, t->range_in[r0 & 31].hi, get_in, NULL)
                          : get_in(t, r0, NULL);
   case T_PATCH:
      if (t->stage == MESA_SHADER_TESS_CTRL)
         return o->ix[0].rel ? ladder(t, o, 0, t->range_out[r0 & 31].lo, t->range_out[r0 & 31].hi, get_pc, NULL) : get_pc(t, r0, NULL);
      return o->ix[0].rel ? ladder(t, o, 0, t->range_in[r0 & 31].lo, t->range_in[r0 & 31].hi, get_in, NULL) : get_in(t, r0, NULL);
   case T_OUTPUT:
      return t->patch_phase ? get_pc(t, r0, NULL) : get_out(t, r0, NULL);
   case T_PRIMITIVEID:
      return nir_replicate(b, nir_load_primitive_id(b), 4);
   case T_CP_ID:
   case T_GS_INSTANCE:
      return nir_replicate(b, nir_load_invocation_id(b), 4);
   case T_FORK_ID:
   case T_JOIN_ID:
      return nir_replicate(b, nir_imm_int(b, t->inst), 4);
   case T_DOMAIN:
      return nir_pad_vector_imm_int(b, nir_load_tess_coord(b), 0, 4);
   case T_THREAD_ID:
      return nir_pad_vector_imm_int(b, nir_load_global_invocation_id(b, 32), 0, 4);
   case T_GROUP_ID:
      return nir_pad_vector_imm_int(b, nir_load_workgroup_id(b), 0, 4);
   case T_LOCAL_ID:
      return nir_pad_vector_imm_int(b, nir_load_local_invocation_id(b), 0, 4);
   case T_LOCAL_INDEX:
      return nir_replicate(b, nir_load_local_invocation_index(b), 4);
   case T_COVERAGE_IN:
      return nir_replicate(b, nir_load_sample_mask_in(b), 4);
   default:
      say(t, "sm5: operand type %u can't be read", o->type);
      t->map->unsupported = true;
      FALLTHROUGH;
   case T_CYCLES:
      return zero4(t);
   }
}

static nir_def *
fetch(struct tr *t, const struct opnd *o, bool fp)
{
   nir_builder *b = &t->b;
   nir_def *v = raw(t, o);
   unsigned s[4];
   for (unsigned i = 0; i < 4; i++)
      s[i] = o->swz[i];
   v = nir_swizzle(b, v, s, 4);
   if (o->abs)
      v = fp ? nir_fabs(b, v) : nir_iabs(b, v);
   if (o->neg)
      v = fp ? nir_fneg(b, v) : nir_ineg(b, v);
   return v;
}

static void
store_reg(struct tr *t, nir_variable **vars, const struct opnd *o, nir_def *v, const char *name)
{
   nir_builder *b = &t->b;
   const unsigned r = o->ix[0].imm & 31;
   if (!o->ix[0].rel) {
      nir_store_var(b, local(t, &vars[r], name), v, o->mask);
      return;
   }
   nir_def *ix = index_of(t, o, 0);
   for (unsigned i = t->range_out[r].lo; i <= t->range_out[r].hi; i++) {
      nir_variable *x = local(t, &vars[i], name);
      nir_store_var(b, x, nir_bcsel(b, nir_ieq_imm(b, ix, i), v, nir_load_var(b, x)), o->mask);
   }
}

static void
put(struct tr *t, const struct ins *i, unsigned n, nir_def *v)
{
   nir_builder *b = &t->b;
   const struct opnd *o = &i->o[n];
   if (o->type == T_NULL)
      return;
   if (v->num_components == 1)
      v = nir_replicate(b, v, 4);
   else if (v->num_components < 4)
      v = nir_pad_vector_imm_int(b, v, 0, 4);
   if (i->tok & (1u << 13) && i->op != O_LD_UAV_TYPED)
      v = nir_fsat(b, v);
   switch (o->type) {
   case T_TEMP:
      nir_store_var(b, local(t, &t->tmp[o->ix[0].imm & 4095], "r"), v, o->mask);
      break;
   case T_INDEXABLE: {
      const unsigned x = o->ix[0].imm & 255;
      if (t->x[x].rel) {
         nir_def *at = nir_iadd_imm(b, nir_ishl_imm(b, index_of(t, o, 1), 4), t->x[x].scratch);
         u_foreach_bit(c, o->mask)
            nir_store_scratch(b, nir_channel(b, v, c), nir_iadd_imm(b, at, c * 4), .align_mul = 4, .write_mask = 1);
      } else if (t->x[x].var && o->ix[1].imm < t->x[x].size) {
         nir_store_array_var_imm(b, t->x[x].var, o->ix[1].imm, v, o->mask);
      }
      break;
   }
   case T_OUTPUT:
      store_reg(t, t->patch_phase ? t->pcv : t->outv, o, v, "o");
      break;
   case T_DEPTH:
   case T_DEPTH_GE:
   case T_DEPTH_LE:
      nir_store_var(b, local(t, &t->odepth, "depth"), v, 1);
      break;
   case T_COVERAGE:
      nir_store_var(b, local(t, &t->omask, "coverage"), v, 1);
      break;
   case T_STENCIL:
      nir_store_var(b, local(t, &t->ostencil, "stencil"), v, 1);
      break;
   default:
      say(t, "sm5: operand type %u can't be written", o->type);
      t->map->unsupported = true;
   }
}

static nir_variable *
io_var(struct tr *t, nir_variable_mode mode, const struct glsl_type *type, const char *name, int location)
{
   nir_foreach_variable_with_modes(v, t->s, mode)
      if (v->data.location == location)
         return v;
   nir_variable *v = nir_variable_create(t->s, mode, type, name);
   v->data.location = location;
   v->data.driver_location = location >= VARYING_SLOT_VAR0 && t->stage != MESA_SHADER_FRAGMENT ? location - VARYING_SLOT_VAR0
      : mode == nir_var_shader_out && t->stage == MESA_SHADER_FRAGMENT && location >= FRAG_RESULT_DATA0 ? location - FRAG_RESULT_DATA0 : 0;
   return v;
}

static void
store_distances(struct tr *t, int location, const char *name, unsigned n, const uint8_t (*rc)[2])
{
   nir_builder *b = &t->b;
   if (!n)
      return;
   nir_variable *v = io_var(t, nir_var_shader_out, glsl_array_type(glsl_float_type(), n, sizeof(float)), name, location);
   v->data.compact = true;
   for (unsigned i = 0; i < n; i++)
      nir_store_array_var_imm(b, v, i, nir_channel(b, nir_load_var(b, local(t, &t->outv[rc[i][0]], "o")), rc[i][1]), 1);
}

static void
store_outputs(struct tr *t)
{
   nir_builder *b = &t->b;
   if (t->stage == MESA_SHADER_FRAGMENT) {
      u_foreach_bit(r, t->out_decl) {
         if (r >= 8)
            continue;
         nir_store_var(b, io_var(t, nir_var_shader_out, vec4_of(type_in(t->in->out, t->in->nout, r)), "color", FRAG_RESULT_DATA0 + r),
                       nir_load_var(b, local(t, &t->outv[r], "o")), 0xf);
      }
      if (t->odepth)
         nir_store_var(b, io_var(t, nir_var_shader_out, glsl_float_type(), "depth", FRAG_RESULT_DEPTH),
                       nir_channel(b, nir_load_var(b, t->odepth), 0), 1);
      if (t->omask)
         nir_store_var(b, io_var(t, nir_var_shader_out, glsl_int_type(), "coverage", FRAG_RESULT_SAMPLE_MASK),
                       nir_channel(b, nir_load_var(b, t->omask), 0), 1);
      if (t->ostencil)
         nir_store_var(b, io_var(t, nir_var_shader_out, glsl_int_type(), "stencil", FRAG_RESULT_STENCIL),
                       nir_channel(b, nir_load_var(b, t->ostencil), 0), 1);
      return;
   }
   if (t->stage == MESA_SHADER_TESS_CTRL) {
      nir_def *me = nir_load_invocation_id(b);
      u_foreach_bit(r, t->out_decl)
         nir_store_array_var(b, io2(t, true, r), me, nir_load_var(b, local(t, &t->outv[r], "o")), 0xf);
      return;
   }
   if (t->stage == MESA_SHADER_COMPUTE)
      return;
   u_foreach_bit(r, t->out_decl) {
      const bool pos = t->out_sv[r] == SV_POSITION;
      nir_store_var(b, io_var(t, nir_var_shader_out, glsl_vec4_type(), pos ? "position" : ralloc_asprintf(t->s, "out%u", r),
                              pos ? VARYING_SLOT_POS : VARYING_SLOT_VAR0 + r), nir_load_var(b, local(t, &t->outv[r], "o")), 0xf);
   }
   uint8_t rc[8][2];
   for (unsigned i = 0; i < t->nclip; i++)
      rc[i][0] = t->clip[i].r, rc[i][1] = t->clip[i].c;
   store_distances(t, VARYING_SLOT_CLIP_DIST0, "clip", t->nclip, rc);
   for (unsigned i = 0; i < t->ncull; i++)
      rc[i][0] = t->cull[i].r, rc[i][1] = t->cull[i].c;
   store_distances(t, VARYING_SLOT_CULL_DIST0, "cull", t->ncull, rc);
   if (t->has_layer && t->stage == MESA_SHADER_GEOMETRY)
      nir_store_var(b, io_var(t, nir_var_shader_out, glsl_int_type(), "layer", VARYING_SLOT_LAYER),
                    nir_channel(b, nir_load_var(b, local(t, &t->outv[t->layer_r], "o")), t->layer_c), 1);
}

static void
store_factor(struct tr *t, bool inner, unsigned i, nir_def *v)
{
   nir_builder *b = &t->b;
   nir_variable *f = io_var(t, nir_var_shader_out, glsl_array_type(glsl_float_type(), inner ? 2 : 4, sizeof(float)),
                            inner ? "inner" : "outer", inner ? VARYING_SLOT_TESS_LEVEL_INNER : VARYING_SLOT_TESS_LEVEL_OUTER);
   f->data.patch = f->data.compact = true;
   nir_store_array_var_imm(b, f, i, t->max_factor > 0 ? nir_fmin(b, v, nir_imm_float(b, t->max_factor)) : v, 1);
}

static void
store_patch(struct tr *t)
{
   nir_builder *b = &t->b;
   for (unsigned r = 0; r < 32; r++) {
      if (!t->pcv[r])
         continue;
      if (t->map->hs_patch + r > 31) {
         say(t, "sm5: no room for patch value %u", r);
         continue;
      }
      nir_variable *v = nir_variable_create(t->s, nir_var_shader_out, glsl_vec4_type(), ralloc_asprintf(t->s, "patch%u", r));
      v->data.location = VARYING_SLOT_PATCH0 + t->map->hs_patch + r;
      v->data.driver_location = r;
      v->data.patch = true;
      nir_store_var(b, v, nir_load_var(b, t->pcv[r]), 0xf);
   }
   for (unsigned i = 0; i < t->nfac; i++) {
      nir_def *v = nir_channel(b, nir_load_var(b, local(t, &t->pcv[t->fac[i].r], "pc")), t->fac[i].c);
      const unsigned n = t->fac[i].name;
      if (n >= SV_QUAD_EDGE && n < SV_QUAD_IN)
         store_factor(t, false, n - SV_QUAD_EDGE, v);
      else if (n < SV_TRI_EDGE)
         store_factor(t, true, n - SV_QUAD_IN, v);
      else if (n < SV_TRI_IN)
         store_factor(t, false, n - SV_TRI_EDGE, v);
      else if (n == SV_TRI_IN)
         store_factor(t, true, 0, v);
      else
         store_factor(t, false, n == SV_LINE_DENSITY ? 0 : 1, v);
   }
}

static enum glsl_base_type
base_of(unsigned ret)
{
   return ret == 3 ? GLSL_TYPE_INT : ret == 4 ? GLSL_TYPE_UINT : GLSL_TYPE_FLOAT;
}

static enum glsl_sampler_dim
dim_of(unsigned d, bool *array)
{
   static const uint8_t dim[] = { GLSL_SAMPLER_DIM_2D, GLSL_SAMPLER_DIM_BUF, GLSL_SAMPLER_DIM_1D, GLSL_SAMPLER_DIM_2D,
      GLSL_SAMPLER_DIM_MS, GLSL_SAMPLER_DIM_3D, GLSL_SAMPLER_DIM_CUBE, GLSL_SAMPLER_DIM_1D, GLSL_SAMPLER_DIM_2D,
      GLSL_SAMPLER_DIM_MS, GLSL_SAMPLER_DIM_CUBE };
   *array = d >= 7 && d <= 10;
   return dim[d <= 10 ? d : 0];
}

static void
input_1d(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const struct opnd *o = &i->o[0];
   const unsigned r = o->ix[0].imm & 31;
   const bool ps = i->op == D_INPUT_PS || i->op == D_INPUT_PS_SGV || i->op == D_INPUT_PS_SIV;
   const bool named = i->op != D_INPUT && i->op != D_INPUT_PS;
   const unsigned sv = named && i->raw < i->end ? i->raw[0] & 0xffff : 0;
   nir_def *v = NULL;
   if (o->type == T_PATCH) {
      nir_variable *p = nir_variable_create(t->s, nir_var_shader_in, glsl_vec4_type(), ralloc_asprintf(t->s, "patch%u", r));
      p->data.location = VARYING_SLOT_PATCH0 + ((t->in->hs_patch + r) & 31);
      p->data.driver_location = r;
      p->data.patch = true;
      if (!t->inv[r])
         t->inv[r] = p;
      else
         exec_node_remove(&p->node);
      v = nir_load_var(b, t->inv[r]);
   } else if (t->stage == MESA_SHADER_VERTEX) {
      if (sv == SV_VERTEX) {
         v = nir_isub(b, nir_load_vertex_id(b), nir_load_first_vertex(b));
      } else if (sv == SV_INSTANCE) {
         v = nir_load_instance_id(b);
      } else {
         if (!t->inv[r]) {
            t->inv[r] = nir_variable_create(t->s, nir_var_shader_in, vec4_of(type_in(t->in->in, t->in->nin, r)),
                                            ralloc_asprintf(t->s, "in%u", r));
            t->inv[r]->data.location = VERT_ATTRIB_GENERIC0 + r;
            t->inv[r]->data.driver_location = r;
         }
         v = nir_load_var(b, t->inv[r]);
      }
   } else if (ps && sv == SV_POSITION) {
      nir_variable *p = io_var(t, nir_var_shader_in, glsl_vec4_type(), "position", VARYING_SLOT_POS);
      v = nir_load_var(b, p);
      v = nir_vector_insert_imm(b, v, nir_frcp(b, nir_channel(b, v, 3)), 3);
   } else if (ps && sv == SV_PRIMITIVE) {
      nir_variable *p = io_var(t, nir_var_shader_in, glsl_int_type(), "primitive", VARYING_SLOT_PRIMITIVE_ID);
      p->data.interpolation = INTERP_MODE_FLAT;
      v = nir_load_var(b, p);
   } else if (ps && sv == SV_FRONT) {
      v = nir_ineg(b, nir_b2i32(b, nir_load_front_face(b, 1)));
   } else if (ps && sv == SV_SAMPLE) {
      v = nir_load_sample_id(b);
      t->s->info.fs.uses_sample_shading = true;
   } else {
      if (!t->inv[r]) {
         nir_variable *p = nir_variable_create(t->s, nir_var_shader_in, glsl_vec4_type(), ralloc_asprintf(t->s, "in%u", r));
         const unsigned m = (i->tok >> 11) & 0xf;
         p->data.location = VARYING_SLOT_VAR0 + r;
         p->data.driver_location = r;
         p->data.interpolation = m == 1 || (named && m == 0) ? INTERP_MODE_FLAT
                               : m == 4 || m == 5 || m == 7 ? INTERP_MODE_NOPERSPECTIVE : INTERP_MODE_SMOOTH;
         p->data.centroid = m == 3 || m == 5;
         p->data.sample = m == 6 || m == 7;
         if (p->data.sample)
            t->s->info.fs.uses_sample_shading = true;
         t->inv[r] = p;
      }
      v = nir_load_var(b, t->inv[r]);
   }
   if (v->num_components == 1)
      v = nir_replicate(b, v, 4);
   nir_def *old = t->ins_[r] ? t->ins_[r] : zero4(t), *c[4];
   for (unsigned k = 0; k < 4; k++)
      c[k] = nir_channel(b, o->mask & (1 << k) ? v : old, k);
   t->ins_[r] = nir_vec(b, c, 4);
}

static void
declare(struct tr *t, const struct ins *i)
{
   nir_shader *s = t->s;
   const struct opnd *o = &i->o[0];
   const unsigned r = o->ix[0].imm, f = (i->tok >> 11) & 0x1fff;
   const uint32_t w = i->raw < i->end ? i->raw[0] : 0;
   switch (i->op) {
   case D_RESOURCE:
   case D_RESOURCE_RAW:
   case D_RESOURCE_STRUCTURED: {
      struct view *v = &t->srv[r & 127];
      v->kind = i->op == D_RESOURCE ? K_TYPED : i->op == D_RESOURCE_RAW ? K_RAW : K_STRUCT;
      v->dim = f & 0x1f;
      v->base = i->op == D_RESOURCE ? w & 0xf : 0;
      v->stride = i->op == D_RESOURCE_STRUCTURED ? w : 0;
      break;
   }
   case D_UAV_TYPED:
   case D_UAV_RAW:
   case D_UAV_STRUCTURED: {
      struct view *v = &t->uav[r & 63];
      v->kind = i->op == D_UAV_TYPED ? K_TYPED : i->op == D_UAV_RAW ? K_RAW : K_STRUCT;
      v->dim = f & 0x1f;
      v->base = i->op == D_UAV_TYPED ? w & 0xf : 0;
      v->stride = i->op == D_UAV_STRUCTURED ? w : 0;
      break;
   }
   case D_TGSM_RAW:
   case D_TGSM_STRUCTURED: {
      struct view *v = &t->gsm[r & 63];
      v->kind = i->op == D_TGSM_RAW ? K_RAW : K_STRUCT;
      v->stride = i->op == D_TGSM_RAW ? 4 : w;
      v->start = s->info.shared_size;
      const uint32_t size = i->op == D_TGSM_RAW ? w : i->raw + 1 < i->end ? w * i->raw[1] : 0;
      s->info.shared_size += (size + 15) & ~15u;
      break;
   }
   case D_INDEX_RANGE: {
      const bool two = o->ndim == 2;
      const unsigned first = o->ix[two ? 1 : 0].imm & 31, last = MIN2(first + MAX2(w, 1) - 1, 31);
      for (unsigned k = first; k <= last; k++) {
         if (o->type == T_OUTPUT || (o->type == T_PATCH && t->stage == MESA_SHADER_TESS_CTRL))
            t->range_out[k].lo = first, t->range_out[k].hi = last;
         else
            t->range_in[k].lo = first, t->range_in[k].hi = last;
      }
      break;
   }
   case D_INPUT:
   case D_INPUT_SGV:
   case D_INPUT_SIV:
   case D_INPUT_PS:
   case D_INPUT_PS_SGV:
   case D_INPUT_PS_SIV:
      if (o->ndim == 2) {
         if ((i->op == D_INPUT_SIV || i->op == D_INPUT_SGV) && (w & 0xffff) == SV_POSITION)
            t->in_sv[o->ix[1].imm & 31] = SV_POSITION;
      } else if (o->ndim == 1 && (o->type == T_INPUT || (o->type == T_PATCH && t->stage == MESA_SHADER_TESS_EVAL))) {
         input_1d(t, i);
      }
      break;
   case D_OUTPUT:
   case D_OUTPUT_SGV:
   case D_OUTPUT_SIV: {
      if (o->type == T_DEPTH_GE || o->type == T_DEPTH_LE)
         s->info.fs.depth_layout = o->type == T_DEPTH_GE ? FRAG_DEPTH_LAYOUT_GREATER : FRAG_DEPTH_LAYOUT_LESS;
      if (o->type != T_OUTPUT)
         break;
      const unsigned q = r & 31, sv = i->op == D_OUTPUT ? 0 : w & 0xffff;
      if (t->patch_phase) {
         if (sv >= SV_QUAD_EDGE && sv <= SV_LINE_DENSITY && t->nfac < ARRAY_SIZE(t->fac) && o->mask) {
            for (unsigned k = 0; k < t->nfac; k++)
               if (t->fac[k].name == sv)
                  return;
            t->fac[t->nfac].name = sv;
            t->fac[t->nfac].r = q;
            t->fac[t->nfac++].c = ffs(o->mask) - 1;
         }
         break;
      }
      t->out_decl |= 1u << q;
      if (sv == SV_POSITION)
         t->out_sv[q] = sv;
      if (sv == SV_LAYER)
         t->has_layer = true, t->layer_r = q, t->layer_c = ffs(o->mask) - 1;
      if (sv == SV_CLIP || sv == SV_CULL) {
         u_foreach_bit(c, o->mask) {
            if (sv == SV_CLIP && t->nclip < 8)
               t->clip[t->nclip].r = q, t->clip[t->nclip++].c = c;
            if (sv == SV_CULL && t->ncull < 8)
               t->cull[t->ncull].r = q, t->cull[t->ncull++].c = c;
         }
      }
      break;
   }
   case D_GLOBAL_FLAGS:
      if (t->stage == MESA_SHADER_FRAGMENT && i->tok & (1 << 13))
         s->info.fs.early_fragment_tests = true;
      break;
   case D_THREAD_GROUP:
      for (unsigned k = 0; k < 3; k++)
         s->info.workgroup_size[k] = i->raw + k < i->end ? i->raw[k] : 1;
      break;
   case D_GS_OUTPUT_TOPOLOGY:
      s->info.gs.output_primitive = (f & 0x7f) == 1 ? MESA_PRIM_POINTS : (f & 0x7f) <= 3 ? MESA_PRIM_LINE_STRIP : MESA_PRIM_TRIANGLE_STRIP;
      break;
   case D_MAX_OUTPUT_VERTEX_COUNT:
      s->info.gs.vertices_out = w;
      break;
   case D_GS_INSTANCE_COUNT:
      s->info.gs.invocations = w;
      break;
   case D_STREAM:
      s->info.gs.active_stream_mask |= 1u << (r & 3);
      break;
   case D_HS_MAX_TESSFACTOR:
      memcpy(&t->max_factor, &w, 4);
      break;
   default:
      break;
   }
}

static nir_variable *
texture(struct tr *t, unsigned treg, unsigned sreg, bool shadow)
{
   struct mw_sm5_map *m = t->map;
   for (unsigned i = 0; i < m->ntex; i++)
      if (m->tex[i].t == treg && m->tex[i].shadow == shadow && (m->tex[i].s == sreg || sreg == MW_NONE))
         return t->texv[i];
   if (m->ntex >= 32) {
      say(t, "sm5: more than 32 textures");
      m->unsupported = true;
      return t->texv[0];
   }
   const unsigned n = m->ntex++;
   bool array;
   const enum glsl_sampler_dim dim = dim_of(t->srv[treg & 127].dim, &array);
   nir_variable *v = nir_variable_create(t->s, nir_var_uniform, glsl_sampler_type(dim, shadow, array, shadow ? GLSL_TYPE_FLOAT :
                                         base_of(t->srv[treg & 127].base)), ralloc_asprintf(t->s, "t%u_%u", treg, sreg));
   v->data.binding = v->data.driver_location = n;
   v->data.explicit_binding = true;
   m->tex[n].t = treg;
   m->tex[n].s = sreg;
   m->tex[n].shadow = shadow;
   BITSET_SET(t->s->info.textures_used, n);
   BITSET_SET(t->s->info.samplers_used, n);
   return t->texv[n] = v;
}

static nir_def *
tex(struct tr *t, nir_texop op, nir_variable *v, bool sampler, unsigned n, const nir_tex_src *src, unsigned comp)
{
   nir_builder *b = &t->b;
   nir_deref_instr *d = nir_build_deref_var(b, v);
   nir_def *r = nir_build_tex_deref_instr(b, op, d, sampler ? d : NULL, n, src);
   nir_tex_instr *x = nir_instr_as_tex(r->parent_instr);
   if (op == nir_texop_tg4)
      x->component = comp;
   return r;
}

static nir_def *
offsets(struct tr *t, const struct ins *i, unsigned n)
{
   nir_def *c[3];
   for (unsigned k = 0; k < n; k++)
      c[k] = nir_imm_int(&t->b, i->off[k]);
   return nir_vec(&t->b, c, n);
}

static unsigned
plain_dims(nir_variable *v)
{
   return glsl_get_sampler_coordinate_components(v->type) - glsl_sampler_type_is_array(v->type);
}

static void
sample(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const bool po = i->op == O_GATHER4_PO || i->op == O_GATHER4_PO_C;
   const bool gather = po || i->op == O_GATHER4 || i->op == O_GATHER4_C;
   const bool cmp = i->op == O_SAMPLE_C || i->op == O_SAMPLE_C_LZ || i->op == O_GATHER4_C || i->op == O_GATHER4_PO_C;
   const struct opnd *to = &i->o[po ? 3 : 2], *so = &i->o[po ? 4 : 3];
   const unsigned rest = po ? 5 : 4;
   nir_variable *v = texture(t, to->ix[0].imm, so->ix[0].imm, cmp);
   const unsigned nc = glsl_get_sampler_coordinate_components(v->type), nd = plain_dims(v);
   nir_def *coord = nir_trim_vector(b, fetch(t, &i->o[1], true), nc);
   nir_tex_src src[6];
   unsigned n = 0;
   nir_texop op = nir_texop_tex;
   if (gather && (po || i->has_off)) {
      nir_def *off = po ? nir_trim_vector(b, fetch(t, &i->o[2], false), nd) : offsets(t, i, nd);
      nir_tex_src lod0 = nir_tex_src_for_ssa(nir_tex_src_lod, nir_imm_int(b, 0));
      nir_def *size = nir_trim_vector(b, tex(t, nir_texop_txs, v, false, 1, &lod0, 0), nd);
      nir_def *by = nir_fdiv(b, nir_i2f32(b, off), nir_i2f32(b, size));
      coord = nir_fadd(b, coord, nir_pad_vector_imm_int(b, by, 0, nc));
   } else if (i->has_off && glsl_get_sampler_dim(v->type) != GLSL_SAMPLER_DIM_CUBE) {
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_offset, offsets(t, i, nd));
   }
   src[n++] = nir_tex_src_for_ssa(nir_tex_src_coord, coord);
   if (gather)
      op = nir_texop_tg4;
   if (cmp)
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_comparator, nir_channel(b, fetch(t, &i->o[rest], true), 0));
   if (i->op == O_SAMPLE_C_LZ) {
      op = nir_texop_txl;
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, nir_imm_float(b, 0));
   } else if (i->op == O_SAMPLE_L) {
      op = nir_texop_txl;
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, nir_channel(b, fetch(t, &i->o[rest], true), 0));
   } else if (i->op == O_SAMPLE_B) {
      op = nir_texop_txb;
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_bias, nir_channel(b, fetch(t, &i->o[rest], true), 0));
   } else if (i->op == O_SAMPLE_D) {
      op = nir_texop_txd;
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_ddx, nir_trim_vector(b, fetch(t, &i->o[rest], true), nd));
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_ddy, nir_trim_vector(b, fetch(t, &i->o[rest + 1], true), nd));
   } else if (i->op == O_LOD) {
      op = nir_texop_lod;
      src[n - 1] = nir_tex_src_for_ssa(nir_tex_src_coord, nir_trim_vector(b, coord, nd));
   }
   nir_def *r = tex(t, op, v, true, n, src, gather ? so->swz[0] : 0);
   r = r->num_components == 1 ? nir_replicate(b, r, 4) : r->num_components < 4 ? nir_pad_vector_imm_int(b, r, 0, 4) : r;
   unsigned s[4] = { to->swz[0], to->swz[1], to->swz[2], to->swz[3] };
   put(t, i, 0, nir_swizzle(b, r, s, 4));
}

static void
load_texel(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const struct opnd *to = &i->o[2];
   nir_variable *v = texture(t, to->ix[0].imm, MW_NONE, false);
   const unsigned nc = glsl_get_sampler_coordinate_components(v->type), nd = plain_dims(v);
   nir_def *at = fetch(t, &i->o[1], false), *coord = nir_trim_vector(b, at, nc);
   if (i->has_off)
      coord = nir_iadd(b, coord, nir_pad_vector_imm_int(b, offsets(t, i, nd), 0, nc));
   nir_tex_src src[2] = { nir_tex_src_for_ssa(nir_tex_src_coord, coord) };
   unsigned n = 1;
   nir_texop op = nir_texop_txf;
   if (glsl_get_sampler_dim(v->type) == GLSL_SAMPLER_DIM_MS) {
      op = nir_texop_txf_ms;
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_ms_index, i->n > 3 ? nir_channel(b, fetch(t, &i->o[3], false), 0) : nir_imm_int(b, 0));
   } else if (glsl_get_sampler_dim(v->type) != GLSL_SAMPLER_DIM_BUF) {
      src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, nir_channel(b, at, 3));
   }
   unsigned s[4] = { to->swz[0], to->swz[1], to->swz[2], to->swz[3] };
   put(t, i, 0, nir_swizzle(b, tex(t, op, v, false, n, src, 0), s, 4));
}

static struct view *
view_of(struct tr *t, const struct opnd *o)
{
   return o->type == T_UAV ? &t->uav[o->ix[0].imm & 63] : o->type == T_TGSM ? &t->gsm[o->ix[0].imm & 63] : &t->srv[o->ix[0].imm & 127];
}

static unsigned
add_buffer(struct tr *t, unsigned kind, unsigned reg)
{
   if (t->map->nbuf >= 32) {
      say(t, "sm5: more than 32 buffers");
      t->map->unsupported = true;
      return 0;
   }
   t->map->buf[t->map->nbuf].kind = kind;
   t->map->buf[t->map->nbuf].reg = reg;
   return t->map->nbuf++;
}

static nir_def *
buffer(struct tr *t, const struct opnd *o)
{
   struct view *v = view_of(t, o);
   if (!v->has_slot) {
      v->has_slot = true;
      v->slot = add_buffer(t, o->type == T_UAV ? MW_UAV : MW_SRV, o->ix[0].imm);
   }
   return nir_imm_int(&t->b, v->slot);
}

static nir_def *
counter(struct tr *t, const struct opnd *o)
{
   struct view *v = view_of(t, o);
   if (!v->has_counter) {
      v->has_counter = true;
      v->counter = add_buffer(t, MW_COUNTER, o->ix[0].imm);
   }
   return nir_imm_int(&t->b, v->counter);
}

static nir_deref_instr *
image(struct tr *t, const struct opnd *o, bool atomic)
{
   struct view *v = view_of(t, o);
   if (!v->img) {
      bool array;
      const enum glsl_sampler_dim dim = dim_of(v->dim, &array);
      const unsigned n = t->map->nimg < 32 ? t->map->nimg++ : 0;
      t->map->img[n] = o->ix[0].imm;
      v->img = nir_variable_create(t->s, nir_var_image, glsl_image_type(dim, array, base_of(v->base)),
                                   ralloc_asprintf(t->s, "u%u", o->ix[0].imm));
      v->img->data.binding = v->img->data.driver_location = n;
      v->img->data.explicit_binding = true;
      BITSET_SET(t->s->info.images_used, n);
      if (dim == GLSL_SAMPLER_DIM_BUF)
         BITSET_SET(t->s->info.image_buffers, n);
   }
   if (atomic)
      v->img->data.image.format = v->base == 3 ? PIPE_FORMAT_R32_SINT : v->base == 4 ? PIPE_FORMAT_R32_UINT : PIPE_FORMAT_R32_FLOAT;
   return nir_build_deref_var(&t->b, v->img);
}

#define IMG(v) .image_dim = glsl_get_sampler_dim((v)->img->type), .image_array = glsl_sampler_type_is_array((v)->img->type), \
               .format = (v)->img->data.image.format

static nir_def *
address(struct tr *t, const struct opnd *o, nir_def *a, nir_def *off)
{
   nir_builder *b = &t->b;
   struct view *v = view_of(t, o);
   nir_def *r = nir_channel(b, a, 0);
   if (v->kind == K_STRUCT)
      r = nir_iadd(b, nir_imul_imm(b, r, v->stride), off ? nir_channel(b, off, 0) : nir_channel(b, a, 1));
   if (o->type == T_TGSM && v->start)
      r = nir_iadd_imm(b, r, v->start);
   return r;
}

static void
load_buffer(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const bool st = i->op == O_LD_STRUCTURED;
   const struct opnd *o = &i->o[st ? 3 : 2];
   nir_def *at = address(t, o, fetch(t, &i->o[1], false), st ? fetch(t, &i->o[2], false) : NULL), *c[4];
   nir_def *slot = o->type == T_TGSM ? NULL : buffer(t, o);
   for (unsigned k = 0; k < 4; k++) {
      if (!(i->o[0].mask & (1 << k))) {
         c[k] = nir_imm_int(b, 0);
         continue;
      }
      nir_def *p = nir_iadd_imm(b, at, 4 * o->swz[k]);
      c[k] = slot ? nir_load_ssbo(b, 1, 32, slot, p, .align_mul = 4) : nir_load_shared(b, 1, 32, p, .align_mul = 4);
   }
   put(t, i, 0, nir_vec(b, c, 4));
}

static void
store_buffer(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const bool st = i->op == O_STORE_STRUCTURED;
   const struct opnd *o = &i->o[0];
   nir_def *at = address(t, o, fetch(t, &i->o[1], false), st ? fetch(t, &i->o[2], false) : NULL);
   nir_def *v = fetch(t, &i->o[st ? 3 : 2], false), *slot = o->type == T_TGSM ? NULL : buffer(t, o);
   u_foreach_bit(k, o->mask) {
      nir_def *p = nir_iadd_imm(b, at, 4 * k), *x = nir_channel(b, v, k);
      if (slot)
         nir_store_ssbo(b, x, slot, p, .align_mul = 4, .write_mask = 1);
      else
         nir_store_shared(b, x, p, .align_mul = 4, .write_mask = 1);
   }
}

static void
atomic(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const bool ret = i->op >= O_IMM_IADD;
   const struct opnd *o = &i->o[ret];
   nir_atomic_op op = nir_atomic_op_iadd;
   bool swap = false;
   switch (i->op) {
   case O_ATOMIC_AND: case O_IMM_AND: op = nir_atomic_op_iand; break;
   case O_ATOMIC_OR: case O_IMM_OR: op = nir_atomic_op_ior; break;
   case O_ATOMIC_XOR: case O_IMM_XOR: op = nir_atomic_op_ixor; break;
   case O_ATOMIC_CMP_STORE: case O_IMM_CMP_EXCH: op = nir_atomic_op_cmpxchg; swap = true; break;
   case O_ATOMIC_IMAX: case O_IMM_IMAX: op = nir_atomic_op_imax; break;
   case O_ATOMIC_IMIN: case O_IMM_IMIN: op = nir_atomic_op_imin; break;
   case O_ATOMIC_UMAX: case O_IMM_UMAX: op = nir_atomic_op_umax; break;
   case O_ATOMIC_UMIN: case O_IMM_UMIN: op = nir_atomic_op_umin; break;
   case O_IMM_EXCH: op = nir_atomic_op_xchg; break;
   default: break;
   }
   nir_def *a = fetch(t, &i->o[ret + 1], false), *v = nir_channel(b, fetch(t, &i->o[ret + 2], false), 0), *w = NULL, *r;
   if (swap)
      w = nir_channel(b, fetch(t, &i->o[ret + 3], false), 0);
   struct view *vw = view_of(t, o);
   if (o->type == T_UAV && vw->kind == K_TYPED) {
      nir_def *d = &image(t, o, true)->def, *z = nir_imm_int(b, 0);
      r = swap ? nir_image_deref_atomic_swap(b, 32, d, a, z, v, w, .atomic_op = op, IMG(vw))
               : nir_image_deref_atomic(b, 32, d, a, z, v, .atomic_op = op, IMG(vw));
   } else {
      nir_def *at = address(t, o, a, NULL);
      if (o->type == T_TGSM)
         r = swap ? nir_shared_atomic_swap(b, 32, at, v, w, .atomic_op = op) : nir_shared_atomic(b, 32, at, v, .atomic_op = op);
      else
         r = swap ? nir_ssbo_atomic_swap(b, 32, buffer(t, o), at, v, w, .atomic_op = op)
                  : nir_ssbo_atomic(b, 32, buffer(t, o), at, v, .atomic_op = op);
   }
   if (ret)
      put(t, i, 0, r);
}

static void
info(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const struct opnd *o = &i->o[i->op == O_RESINFO ? 2 : 1];
   nir_def *z = nir_imm_int(b, 0), *c[4] = { z, z, z, z };
   if (i->op == O_SAMPLE_INFO) {
      if (o->type == T_RESOURCE)
         c[0] = tex(t, nir_texop_texture_samples, texture(t, o->ix[0].imm, MW_NONE, false), false, 0, NULL, 0);
      else
         c[0] = nir_imm_int(b, 1);
      if (!((i->tok >> 11) & 1))
         c[0] = nir_u2f32(b, c[0]);
      put(t, i, 0, nir_vec(b, c, 4));
      return;
   }
   struct view *v = view_of(t, o);
   if (i->op == O_BUFINFO) {
      if (v->kind != K_TYPED) {
         nir_def *n = nir_get_ssbo_size(b, buffer(t, o));
         c[0] = v->kind == K_STRUCT && v->stride ? nir_udiv_imm(b, n, v->stride) : n;
      } else if (o->type == T_UAV) {
         nir_def *d = &image(t, o, false)->def;
         c[0] = nir_image_deref_size(b, 1, 32, d, z, IMG(v));
      } else {
         c[0] = tex(t, nir_texop_txs, texture(t, o->ix[0].imm, MW_NONE, false), false, 0, NULL, 0);
      }
      put(t, i, 0, nir_replicate(b, c[0], 4));
      return;
   }
   nir_def *n;
   bool array;
   if (o->type == T_UAV) {
      nir_def *d = &image(t, o, false)->def;
      array = glsl_sampler_type_is_array(v->img->type);
      n = nir_image_deref_size(b, glsl_get_sampler_coordinate_components(v->img->type), 32, d, z, IMG(v));
      c[3] = nir_imm_int(b, 1);
   } else {
      nir_variable *x = texture(t, o->ix[0].imm, MW_NONE, false);
      const bool ms = glsl_get_sampler_dim(x->type) == GLSL_SAMPLER_DIM_MS;
      nir_tex_src lod = nir_tex_src_for_ssa(nir_tex_src_lod, nir_channel(b, fetch(t, &i->o[1], false), 0));
      array = glsl_sampler_type_is_array(x->type);
      n = tex(t, nir_texop_txs, x, false, ms ? 0 : 1, &lod, 0);
      c[3] = ms ? nir_imm_int(b, 1) : tex(t, nir_texop_query_levels, x, false, 0, NULL, 0);
   }
   const unsigned ret = (i->tok >> 11) & 3, nc = n->num_components;
   for (unsigned k = 0; k < nc && k < 3; k++)
      c[k] = nir_channel(b, n, k);
   for (unsigned k = 0; k < 4 && ret != 2; k++) {
      c[k] = nir_u2f32(b, c[k]);
      if (ret == 1 && k < nc - array)
         c[k] = nir_frcp(b, c[k]);
   }
   nir_def *r = nir_vec(b, c, 4);
   unsigned s[4] = { o->swz[0], o->swz[1], o->swz[2], o->swz[3] };
   put(t, i, 0, nir_swizzle(b, r, s, 4));
}

static void
evaluate(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
   const struct opnd *o = &i->o[1];
   nir_variable *v = o->type == T_INPUT ? t->inv[o->ix[0].imm & 31] : NULL;
   nir_def *r;
   if (!v) {
      put(t, i, 0, fetch(t, o, true));
      return;
   }
   nir_def *d = &nir_build_deref_var(b, v)->def;
   if (i->op == O_EVAL_CENTROID) {
      r = nir_interp_deref_at_centroid(b, 4, 32, d);
   } else if (i->op == O_EVAL_SAMPLE_INDEX) {
      r = nir_interp_deref_at_sample(b, 4, 32, d, nir_channel(b, fetch(t, &i->o[2], false), 0));
   } else {
      nir_def *f = nir_trim_vector(b, fetch(t, &i->o[2], false), 2);
      f = nir_fmul_imm(b, nir_i2f32(b, nir_ishr_imm(b, nir_ishl_imm(b, f, 28), 28)), 1.0 / 16);
      r = nir_interp_deref_at_offset(b, 4, 32, d, f);
   }
   unsigned s[4] = { o->swz[0], o->swz[1], o->swz[2], o->swz[3] };
   r = nir_swizzle(b, r, s, 4);
   if (o->abs)
      r = nir_fabs(b, r);
   if (o->neg)
      r = nir_fneg(b, r);
   put(t, i, 0, r);
}

static nir_def *
test(struct tr *t, const struct ins *i, unsigned n)
{
   nir_def *v = nir_channel(&t->b, fetch(t, &i->o[n], false), 0);
   return i->tok & (1 << 18) ? nir_ine_imm(&t->b, v, 0) : nir_ieq_imm(&t->b, v, 0);
}

static void
leave(struct tr *t, bool again)
{
   for (unsigned d = t->depth; d--;) {
      if (t->ctl[d].kind == C_IF)
         continue;
      if (again && t->ctl[d].kind == C_SWITCH) {
         nir_store_var(&t->b, t->ctl[d].cont, nir_imm_int(&t->b, 1), 1);
         nir_jump(&t->b, nir_jump_break);
      } else {
         nir_jump(&t->b, again ? nir_jump_continue : nir_jump_break);
      }
      return;
   }
}

static void
finish(struct tr *t)
{
   if (t->stage == MESA_SHADER_TESS_CTRL) {
      say(t, "sm5: early return in a hull shader");
      return;
   }
   if (t->stage != MESA_SHADER_GEOMETRY)
      store_outputs(t);
   nir_jump(&t->b, nir_jump_return);
   t->has_ret = true;
}

static nir_def *
no_case(struct tr *t, struct ctl *c)
{
   nir_def *r = nir_imm_true(&t->b);
   struct ins i;
   unsigned nest = 0;
   for (const uint32_t *p = c->at; p < t->end;) {
      p = read_ins(t, p, &i);
      if (i.op == O_SWITCH)
         nest++;
      else if (i.op == O_ENDSWITCH && !nest--)
         break;
      else if (i.op == O_CASE && !nest)
         r = nir_iand(&t->b, r, nir_ine_imm(&t->b, c->sel, i.o[0].imm[0]));
   }
   return r;
}

static bool flow(struct tr *t, const struct ins *i, const uint32_t *next);
static void translate(struct tr *t, const struct ins *i);

static void
call(struct tr *t, const struct opnd *o)
{
   const uint32_t *p = t->label[o->ix[0].imm & 255];
   const unsigned base = t->base;
   if (!p || t->calls >= 16) {
      say(t, "sm5: call of subroutine %u not translated", o->ix[0].imm);
      t->map->unsupported = true;
      return;
   }
   nir_loop *l = nir_push_loop(&t->b);
   t->calls++;
   t->base = t->depth;
   t->is_dead = false;
   while (p < t->end) {
      struct ins i;
      p = read_ins(t, p, &i);
      if (i.op == O_LABEL || (i.op == O_RET && t->depth == t->base && !(t->is_dead && t->dead)))
         break;
      if (!flow(t, &i, p) && !t->is_dead)
         translate(t, &i);
   }
   if (!nir_block_ends_in_jump(nir_cursor_current_block(t->b.cursor)))
      nir_jump(&t->b, nir_jump_break);
   nir_pop_loop(&t->b, l);
   t->calls--;
   t->base = base;
   t->is_dead = false;
}

static void
back(struct tr *t)
{
   if (!t->calls) {
      finish(t);
      return;
   }
   for (unsigned d = t->base; d < t->depth; d++) {
      if (t->ctl[d].kind != C_IF) {
         say(t, "sm5: return out of a loop in a subroutine");
         t->map->unsupported = true;
      }
   }
   nir_jump(&t->b, nir_jump_break);
}

static bool
flow(struct tr *t, const struct ins *i, const uint32_t *next)
{
   nir_builder *b = &t->b;
   struct ctl *c = t->depth ? &t->ctl[t->depth - 1] : NULL;
   if (t->is_dead) {
      if (i->op == O_IF || i->op == O_LOOP || i->op == O_SWITCH)
         t->dead++;
      else if ((i->op == O_ENDIF || i->op == O_ENDLOOP || i->op == O_ENDSWITCH) && t->dead)
         t->dead--;
      else if (!t->dead && t->depth && (i->op == O_ENDIF || i->op == O_ENDLOOP || i->op == O_ENDSWITCH || i->op == O_ELSE ||
                                        i->op == O_CASE || i->op == O_DEFAULT))
         t->is_dead = false;
      if (t->is_dead || i->op == O_IF)
         return true;
   }
   if (c && c->kind == C_SWITCH && c->label && i->op != O_CASE && i->op != O_DEFAULT && i->op != O_ENDSWITCH) {
      c->nif = nir_push_if(b, nir_ine_imm(b, nir_load_var(b, c->hit), 0));
      c->open = true;
      c->label = false;
   }
   switch (i->op) {
   case O_IF:
   case O_LOOP:
   case O_SWITCH:
      if (t->depth >= ARRAY_SIZE(t->ctl)) {
         t->map->unsupported = true;
         return true;
      }
      c = &t->ctl[t->depth];
      memset(c, 0, sizeof *c);
      if (i->op == O_IF) {
         c->kind = C_IF;
         c->nif = nir_push_if(b, test(t, i, 0));
      } else if (i->op == O_LOOP) {
         c->kind = C_LOOP;
         c->loop = nir_push_loop(b);
      } else {
         c->kind = C_SWITCH;
         c->sel = nir_channel(b, fetch(t, &i->o[0], false), 0);
         c->hit = nir_local_variable_create(b->impl, glsl_int_type(), "hit");
         c->cont = nir_local_variable_create(b->impl, glsl_int_type(), "cont");
         nir_store_var(b, c->hit, nir_imm_int(b, 0), 1);
         nir_store_var(b, c->cont, nir_imm_int(b, 0), 1);
         c->at = next;
         c->loop = nir_push_loop(b);
      }
      t->depth++;
      return true;
   case O_ELSE:
      if (c && c->kind == C_IF)
         nir_push_else(b, c->nif);
      return true;
   case O_ENDIF:
      if (c && c->kind == C_IF) {
         nir_pop_if(b, c->nif);
         t->depth--;
      }
      return true;
   case O_ENDLOOP:
      if (c && c->kind == C_LOOP) {
         nir_pop_loop(b, c->loop);
         t->depth--;
      }
      return true;
   case O_CASE:
   case O_DEFAULT: {
      if (!c || c->kind != C_SWITCH)
         return true;
      if (c->open)
         nir_pop_if(b, c->nif);
      c->open = false;
      c->label = true;
      nir_def *m = i->op == O_CASE ? nir_ieq_imm(b, c->sel, i->o[0].imm[0]) : no_case(t, c);
      nir_store_var(b, c->hit, nir_ior(b, nir_load_var(b, c->hit), nir_b2i32(b, m)), 1);
      return true;
   }
   case O_ENDSWITCH:
      if (!c || c->kind != C_SWITCH)
         return true;
      if (c->open)
         nir_pop_if(b, c->nif);
      nir_jump(b, nir_jump_break);
      nir_pop_loop(b, c->loop);
      t->depth--;
      for (unsigned d = t->depth; d--;) {
         if (t->ctl[d].kind == C_IF)
            continue;
         nir_push_if(b, nir_ine_imm(b, nir_load_var(b, c->cont), 0));
         leave(t, true);
         nir_pop_if(b, NULL);
         break;
      }
      return true;
   case O_BREAK:
   case O_CONTINUE:
      leave(t, i->op == O_CONTINUE);
      t->is_dead = true;
      t->dead = 0;
      return true;
   case O_BREAKC:
   case O_CONTINUEC:
      nir_push_if(b, test(t, i, 0));
      leave(t, i->op == O_CONTINUEC);
      nir_pop_if(b, NULL);
      return true;
   case O_RET:
      if (t->depth || t->calls)
         back(t);
      t->is_dead = true;
      t->dead = 0;
      return true;
   case O_RETC:
      nir_push_if(b, test(t, i, 0));
      back(t);
      nir_pop_if(b, NULL);
      return true;
   case O_CALL:
      call(t, &i->o[0]);
      return true;
   case O_CALLC:
      nir_push_if(b, test(t, i, 0));
      call(t, &i->o[1]);
      nir_pop_if(b, NULL);
      return true;
   default:
      return false;
   }
}

static nir_def *mask32(nir_builder *b, nir_def *c) { return nir_ineg(b, nir_b2i32(b, c)); }

static nir_def *
from_top(nir_builder *b, nir_def *v)
{
   return nir_bcsel(b, nir_ieq_imm(b, v, ~0u), v, nir_isub(b, nir_imm_ivec4(b, 31, 31, 31, 31), v));
}

static nir_def *
bitfield(nir_builder *b, nir_def *w, nir_def *o, nir_def *v, bool sign)
{
   w = nir_iand_imm(b, w, 31);
   o = nir_iand_imm(b, o, 31);
   nir_def *k = nir_imm_ivec4(b, 32, 32, 32, 32), *n = nir_umin(b, w, nir_isub(b, k, o));
   nir_def *up = nir_iand_imm(b, nir_isub(b, nir_isub(b, k, n), o), 31), *down = nir_iand_imm(b, nir_isub(b, k, n), 31);
   nir_def *x = nir_ishl(b, v, up);
   x = sign ? nir_ishr(b, x, down) : nir_ushr(b, x, down);
   return nir_bcsel(b, nir_ieq_imm(b, w, 0), nir_imm_ivec4(b, 0, 0, 0, 0), x);
}

static void
translate(struct tr *t, const struct ins *i)
{
   nir_builder *b = &t->b;
#define F(n) fetch(t, &i->o[n], true)
#define I(n) fetch(t, &i->o[n], false)
#define P(v) put(t, i, 0, v)
#define OP1(o, f) case o: P(nir_##f(b, F(1))); break
#define OP2(o, f) case o: P(nir_##f(b, F(1), F(2))); break
#define IOP1(o, f) case o: P(nir_##f(b, I(1))); break
#define IOP2(o, f) case o: P(nir_##f(b, I(1), I(2))); break
#define CMP(o, f) case o: P(mask32(b, nir_##f(b, F(1), F(2)))); break
#define ICMP(o, f) case o: P(mask32(b, nir_##f(b, I(1), I(2)))); break
#define SH(o, f) case o: P(nir_##f(b, I(1), nir_iand_imm(b, I(2), 31))); break
   switch (i->op) {
   case O_NOP: case O_LABEL: break;
   case O_MOV: P(F(1)); break;
   OP2(O_ADD, fadd); OP2(O_MUL, fmul); OP2(O_DIV, fdiv); OP2(O_MIN, fmin); OP2(O_MAX, fmax);
   case O_MAD: P(nir_fadd(b, nir_fmul(b, F(1), F(2)), F(3))); break;
   case O_DP2: P(nir_fdot2(b, nir_trim_vector(b, F(1), 2), nir_trim_vector(b, F(2), 2))); break;
   case O_DP3: P(nir_fdot3(b, nir_trim_vector(b, F(1), 3), nir_trim_vector(b, F(2), 3))); break;
   case O_DP4: P(nir_fdot4(b, F(1), F(2))); break;
   OP1(O_EXP, fexp2); OP1(O_LOG, flog2); OP1(O_FRC, ffract); OP1(O_SQRT, fsqrt); OP1(O_RSQ, frsq); OP1(O_RCP, frcp);
   OP1(O_ROUND_NE, fround_even); OP1(O_ROUND_NI, ffloor); OP1(O_ROUND_PI, fceil); OP1(O_ROUND_Z, ftrunc);
   OP1(O_DERIV_RTX, ddx); OP1(O_DERIV_RTY, ddy); OP1(O_DERIV_RTX_COARSE, ddx_coarse); OP1(O_DERIV_RTY_COARSE, ddy_coarse);
   OP1(O_DERIV_RTX_FINE, ddx_fine); OP1(O_DERIV_RTY_FINE, ddy_fine);
   CMP(O_EQ, feq); CMP(O_NE, fneu); CMP(O_LT, flt); CMP(O_GE, fge);
   ICMP(O_IEQ, ieq); ICMP(O_INE, ine); ICMP(O_ILT, ilt); ICMP(O_IGE, ige); ICMP(O_ULT, ult); ICMP(O_UGE, uge);
   IOP2(O_IADD, iadd); IOP2(O_AND, iand); IOP2(O_OR, ior); IOP2(O_XOR, ixor); IOP2(O_IMAX, imax); IOP2(O_IMIN, imin);
   IOP2(O_UMAX, umax); IOP2(O_UMIN, umin); IOP1(O_NOT, inot); IOP1(O_INEG, ineg); IOP1(O_ITOF, i2f32); IOP1(O_UTOF, u2f32);
   SH(O_ISHL, ishl); SH(O_ISHR, ishr); SH(O_USHR, ushr);
   case O_IMAD: case O_UMAD: P(nir_iadd(b, nir_imul(b, I(1), I(2)), I(3))); break;
   case O_FTOI:
   case O_FTOU: {
      nir_def *v = F(1);
      b->exact = true;
      nir_def *number = nir_feq(b, v, v);
      b->exact = false;
      v = nir_bcsel(b, number, v, nir_imm_vec4(b, 0, 0, 0, 0));
      if (i->op == O_FTOI)
         P(nir_f2i32(b, nir_fclamp(b, v, nir_replicate(b, nir_imm_float(b, -2147483648.0f), 4), nir_replicate(b, nir_imm_float(b, 2147483520.0f), 4))));
      else
         P(nir_f2u32(b, nir_fclamp(b, v, nir_imm_vec4(b, 0, 0, 0, 0), nir_replicate(b, nir_imm_float(b, 4294967040.0f), 4))));
      break;
   }
   case O_IMUL:
   case O_UMUL: {
      nir_def *x = I(2), *y = I(3);
      nir_def *lo = nir_imul(b, x, y);
      if (i->o[0].type != T_NULL)
         P(i->op == O_IMUL ? nir_imul_high(b, x, y) : nir_umul_high(b, x, y));
      put(t, i, 1, lo);
      break;
   }
   case O_UDIV: {
      nir_def *x = I(2), *y = I(3), *z = nir_ieq_imm(b, y, 0), *all = nir_imm_ivec4(b, -1, -1, -1, -1);
      nir_def *safe = nir_bcsel(b, z, nir_imm_ivec4(b, 1, 1, 1, 1), y);
      nir_def *q = nir_bcsel(b, z, all, nir_udiv(b, x, safe)), *m = nir_bcsel(b, z, all, nir_umod(b, x, safe));
      P(q);
      put(t, i, 1, m);
      break;
   }
   case O_UADDC:
   case O_USUBB: {
      nir_def *x = I(2), *y = I(3);
      nir_def *r = i->op == O_UADDC ? nir_iadd(b, x, y) : nir_isub(b, x, y);
      nir_def *c = nir_b2i32(b, i->op == O_UADDC ? nir_ult(b, r, x) : nir_ult(b, x, y));
      P(r);
      put(t, i, 1, c);
      break;
   }
   case O_SINCOS: {
      nir_def *x = F(2), *s = i->o[0].type != T_NULL ? nir_fsin(b, x) : NULL, *c = i->o[1].type != T_NULL ? nir_fcos(b, x) : NULL;
      if (s)
         P(s);
      if (c)
         put(t, i, 1, c);
      break;
   }
   case O_MOVC: P(nir_bcsel(b, nir_ine_imm(b, I(1), 0), F(2), F(3))); break;
   case O_SWAPC: {
      nir_def *c = nir_ine_imm(b, I(2), 0), *x = F(3), *y = F(4);
      P(nir_bcsel(b, c, y, x));
      put(t, i, 1, nir_bcsel(b, c, x, y));
      break;
   }
   case O_F32TOF16:
   case O_F16TOF32: {
      nir_def *v = i->op == O_F32TOF16 ? F(1) : I(1), *c[4];
      for (unsigned k = 0; k < 4; k++) {
         nir_def *x = nir_channel(b, v, k);
         c[k] = i->op == O_F32TOF16 ? nir_pack_half_2x16(b, nir_vec2(b, x, nir_imm_float(b, 0)))
                                    : nir_channel(b, nir_unpack_half_2x16(b, x), 0);
      }
      P(nir_vec(b, c, 4));
      break;
   }
   IOP1(O_COUNTBITS, bit_count); IOP1(O_FIRSTBIT_LO, find_lsb); IOP1(O_BFREV, bitfield_reverse);
   case O_FIRSTBIT_HI: P(from_top(b, nir_ufind_msb(b, I(1)))); break;
   case O_FIRSTBIT_SHI: P(from_top(b, nir_ifind_msb(b, I(1)))); break;
   case O_UBFE: case O_IBFE: P(bitfield(b, I(1), I(2), I(3), i->op == O_IBFE)); break;
   case O_BFI: {
      nir_def *w = nir_iand_imm(b, I(1), 31), *o = nir_iand_imm(b, I(2), 31), *one = nir_imm_ivec4(b, 1, 1, 1, 1);
      nir_def *m = nir_ishl(b, nir_isub(b, nir_ishl(b, one, w), one), o);
      P(nir_ior(b, nir_iand(b, nir_ishl(b, I(3), o), m), nir_iand(b, I(4), nir_inot(b, m))));
      break;
   }
   case O_MSAD: {
      nir_def *ref = I(1), *src = I(2), *sum = I(3);
      for (unsigned k = 0; k < 32; k += 8) {
         nir_def *x = nir_iand_imm(b, nir_ushr_imm(b, ref, k), 255), *y = nir_iand_imm(b, nir_ushr_imm(b, src, k), 255);
         nir_def *d = nir_iabs(b, nir_isub(b, x, y));
         sum = nir_iadd(b, sum, nir_bcsel(b, nir_ieq_imm(b, x, 0), nir_imm_ivec4(b, 0, 0, 0, 0), d));
      }
      P(sum);
      break;
   }
   case O_DISCARD:
      nir_discard_if(b, test(t, i, 0));
      t->s->info.fs.uses_discard = true;
      break;
   case O_SAMPLE: case O_SAMPLE_C: case O_SAMPLE_C_LZ: case O_SAMPLE_L: case O_SAMPLE_D: case O_SAMPLE_B: case O_LOD:
   case O_GATHER4: case O_GATHER4_C: case O_GATHER4_PO: case O_GATHER4_PO_C:
      sample(t, i);
      break;
   case O_LD: case O_LD_MS: load_texel(t, i); break;
   case O_RESINFO: case O_BUFINFO: case O_SAMPLE_INFO: info(t, i); break;
   case O_SAMPLE_POS: P(zero4(t)); break;
   case O_LD_RAW: case O_LD_STRUCTURED: load_buffer(t, i); break;
   case O_STORE_RAW: case O_STORE_STRUCTURED: store_buffer(t, i); break;
   case O_LD_UAV_TYPED: {
      const struct opnd *o = &i->o[2];
      struct view *v = view_of(t, o);
      nir_def *at = I(1), *d = &image(t, o, false)->def, *z = nir_imm_int(b, 0);
      nir_def *r = nir_image_deref_load(b, 4, 32, d, at, z, z, IMG(v), .dest_type = nir_get_nir_type_for_glsl_base_type(base_of(v->base)));
      unsigned s[4] = { o->swz[0], o->swz[1], o->swz[2], o->swz[3] };
      P(nir_swizzle(b, r, s, 4));
      break;
   }
   case O_STORE_UAV_TYPED: {
      struct view *v = view_of(t, &i->o[0]);
      nir_def *at = I(1), *x = I(2), *d = &image(t, &i->o[0], false)->def, *z = nir_imm_int(b, 0);
      nir_image_deref_store(b, d, at, z, x, z, IMG(v), .src_type = nir_get_nir_type_for_glsl_base_type(base_of(v->base)));
      break;
   }
   case O_IMM_ALLOC:
      P(nir_ssbo_atomic(b, 32, counter(t, &i->o[1]), nir_imm_int(b, 0), nir_imm_int(b, 1), .atomic_op = nir_atomic_op_iadd));
      break;
   case O_IMM_CONSUME:
      P(nir_iadd_imm(b, nir_ssbo_atomic(b, 32, counter(t, &i->o[1]), nir_imm_int(b, 0), nir_imm_int(b, -1), .atomic_op = nir_atomic_op_iadd), -1));
      break;
   case O_SYNC: {
      nir_variable_mode m = 0;
      const bool group = i->tok & (1 << 11), cs = t->stage == MESA_SHADER_COMPUTE;
      if (i->tok & (1 << 12))
         m |= nir_var_mem_shared;
      if (i->tok & (3 << 13))
         m |= nir_var_mem_ssbo | nir_var_image;
      nir_barrier(b, .execution_scope = group && cs ? SCOPE_WORKGROUP : SCOPE_NONE,
                  .memory_scope = !m ? SCOPE_NONE : i->tok & (1 << 14) || !cs ? SCOPE_QUEUE_FAMILY : SCOPE_WORKGROUP,
                  .memory_semantics = m ? NIR_MEMORY_ACQ_REL : 0, .memory_modes = m);
      break;
   }
   case O_EVAL_SNAPPED: case O_EVAL_SAMPLE_INDEX: case O_EVAL_CENTROID: evaluate(t, i); break;
   case O_EMIT: case O_EMIT_STREAM: case O_EMITTHENCUT: case O_EMITTHENCUT_STREAM: case O_CUT: case O_CUT_STREAM: {
      const unsigned st = i->n ? i->o[0].ix[0].imm & 3 : 0;
      const bool cut = i->op != O_EMIT && i->op != O_EMIT_STREAM;
      if (i->op != O_CUT && i->op != O_CUT_STREAM) {
         store_outputs(t);
         nir_emit_vertex(b, .stream_id = st);
      }
      if (cut)
         nir_end_primitive(b, .stream_id = st);
      break;
   }
   default:
      if (i->op >= O_ATOMIC_AND && i->op <= O_IMM_UMIN) {
         atomic(t, i);
         break;
      }
      say(t, "sm5: instruction %u not translated", i->op);
      t->map->unsupported = true;
   }
}

static void
scan_operand(struct tr *t, const struct opnd *o)
{
   if (o->type == T_INDEXABLE && o->ix[1].rel)
      t->x[o->ix[0].imm & 255].rel = true;
   for (unsigned d = 0; d < o->ndim; d++)
      if (o->ix[d].rel)
         scan_operand(t, o->ix[d].rel);
}

static void
run(struct tr *t, const uint32_t *p, const uint32_t *end)
{
   struct ins i;
   t->is_dead = false;
   t->dead = 0;
   while (p < end) {
      const uint32_t *next = read_ins(t, p, &i);
      if (i.op == O_CUSTOMDATA || i.op == O_HS_CONTROL_POINT_PHASE || i.op == O_HS_FORK_PHASE || i.op == O_HS_JOIN_PHASE) {
      } else if (is_dcl(i.op)) {
         declare(t, &i);
      } else if (!flow(t, &i, next) && !t->is_dead) {
         translate(t, &i);
      }
      p = next;
   }
}

static void
hull(struct tr *t, struct phase *ph, unsigned n)
{
   nir_builder *b = &t->b;
   bool cp = false, open = false;
   for (unsigned k = 0; k < n; k++) {
      t->patch_phase = ph[k].op == O_HS_FORK_PHASE || ph[k].op == O_HS_JOIN_PHASE;
      if (t->patch_phase && !open) {
         if (!cp) {
            nir_def *me = nir_load_invocation_id(b);
            for (unsigned i = 0; i < t->in->nout; i++) {
               const unsigned r = t->in->out[i].reg & 31;
               if (t->out_decl & (1u << r))
                  continue;
               t->out_decl |= 1u << r;
               nir_store_array_var(b, io2(t, true, r), me, nir_load_array_var(b, io2(t, false, r), me), 0xf);
            }
         } else {
            store_outputs(t);
         }
         nir_barrier(b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP,
                     .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_shader_out);
         nir_push_if(b, nir_ieq_imm(b, nir_load_invocation_id(b), 0));
         open = true;
      }
      if (ph[k].op == O_HS_CONTROL_POINT_PHASE)
         cp = true;
      t->phase_op = ph[k].op;
      for (unsigned i = 0; i < 32; i++)
         t->range_in[i].lo = t->range_in[i].hi = t->range_out[i].lo = t->range_out[i].hi = i;
      for (t->inst = 0; t->inst < ph[k].count; t->inst++)
         run(t, ph[k].at, ph[k].end);
   }
   if (open) {
      store_patch(t);
      nir_pop_if(b, NULL);
   } else if (cp) {
      store_outputs(t);
   }
}

nir_shader *
mw_sm5_to_nir(struct pipe_screen *screen, const struct mw_sm5_in *in, struct mw_sm5_map *map)
{
   static const gl_shader_stage stages[] = { MESA_SHADER_FRAGMENT, MESA_SHADER_VERTEX, MESA_SHADER_GEOMETRY,
                                             MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL, MESA_SHADER_COMPUTE };
   const unsigned kind = in->code[0] >> 16;
   memset(map, 0, sizeof *map);
   if (kind >= ARRAY_SIZE(stages) || in->code[1] < 2)
      return NULL;
   const gl_shader_stage stage = stages[kind];
   const nir_shader_compiler_options *opt = screen->get_compiler_options(screen, PIPE_SHADER_IR_NIR, pipe_shader_type_from_mesa(stage));
   struct tr *t = rzalloc(NULL, struct tr);
   t->b = nir_builder_init_simple_shader(stage, opt, "SM5 %s", _mesa_shader_stage_to_abbrev(stage));
   nir_shader *s = t->s = t->b.shader;
   t->in = in;
   t->map = map;
   t->stage = stage;
   t->end = in->code + in->code[1];
   for (unsigned i = 0; i < 32; i++)
      t->range_in[i].lo = t->range_in[i].hi = t->range_out[i].lo = t->range_out[i].hi = i;

   s->info.internal = false;
   s->info.separate_shader = true;
   s->info.subgroup_size = SUBGROUP_SIZE_UNIFORM;
   if (stage == MESA_SHADER_FRAGMENT) {
      s->info.fs.untyped_color_outputs = true;
      s->info.fs.origin_upper_left = true;
   } else if (stage == MESA_SHADER_GEOMETRY) {
      s->info.gs.invocations = 1;
      s->info.gs.active_stream_mask = 1;
   }

   struct phase *ph = rzalloc_array(t, struct phase, 256);
   unsigned nph = 0;
   struct { unsigned n, size; } xs[256];
   memset(xs, 0, sizeof xs);
   for (const uint32_t *p = in->code + 2; p < t->end;) {
      struct ins i;
      const uint32_t *at = p;
      p = read_ins(t, p, &i);
      if (i.op == O_CUSTOMDATA) {
         if (i.tok >> 11 == 3) {
            map->icb = i.raw;
            map->icb_dwords = i.end - i.raw;
         }
         continue;
      }
      const uint32_t w = i.raw < i.end ? i.raw[0] : 0;
      const unsigned f = (i.tok >> 11) & 0x3f;
      switch (i.op) {
      case O_HS_DECLS: case O_HS_CONTROL_POINT_PHASE: case O_HS_FORK_PHASE: case O_HS_JOIN_PHASE:
         if (nph)
            ph[nph - 1].end = at;
         if (nph < 256) {
            ph[nph].op = i.op;
            ph[nph].at = p;
            ph[nph].end = t->end;
            ph[nph++].count = 1;
         }
         break;
      case D_HS_FORK_INSTANCES: case D_HS_JOIN_INSTANCES:
         if (nph)
            ph[nph - 1].count = w;
         break;
      case O_LABEL: t->label[i.o[0].ix[0].imm & 255] = p; break;
      case D_OUTPUT_CONTROL_POINT_COUNT: map->hs_cp = f; break;
      case D_TESS_DOMAIN: t->domain = f & 3; break;
      case D_TESS_PARTITIONING: map->hs_spacing = f & 7; break;
      case D_TESS_OUTPUT_PRIMITIVE: map->hs_prim = f & 7; break;
      case D_GS_INPUT_PRIMITIVE: {
         static const uint8_t prim[] = { 0, MESA_PRIM_POINTS, MESA_PRIM_LINES, MESA_PRIM_TRIANGLES, 0, 0, MESA_PRIM_LINES_ADJACENCY, MESA_PRIM_TRIANGLES_ADJACENCY };
         static const uint8_t verts[] = { 1, 1, 2, 3, 1, 1, 4, 6 };
         s->info.gs.input_primitive = prim[f < 8 ? f : 1];
         s->info.gs.vertices_in = verts[f < 8 ? f : 1];
         break;
      }
      case D_INDEXABLE_TEMP:
         if (i.raw + 1 < i.end && w < 256)
            t->x[w].size = MAX2(t->x[w].size, i.raw[1]);
         break;
      default:
         if (!is_dcl(i.op))
            for (unsigned k = 0; k < i.n; k++)
               scan_operand(t, &i.o[k]);
      }
   }
   for (unsigned x = 0; x < 256; x++) {
      if (!t->x[x].size)
         continue;
      if (t->x[x].rel) {
         t->x[x].scratch = s->scratch_size;
         s->scratch_size += t->x[x].size * 16;
      } else {
         t->x[x].var = nir_local_variable_create(t->b.impl, glsl_array_type(glsl_vec4_type(), t->x[x].size, 0), "x");
      }
   }

   if (stage == MESA_SHADER_TESS_CTRL) {
      s->info.tess.tcs_vertices_out = map->hs_cp ? map->hs_cp : 1;
      for (unsigned i = 0; i < in->nout; i++)
         map->hs_patch = MAX2(map->hs_patch, (in->out[i].reg & 31) + 1);
   } else if (stage == MESA_SHADER_TESS_EVAL) {
      s->info.tess._primitive_mode = t->domain == 1 ? TESS_PRIMITIVE_ISOLINES : t->domain == 2 ? TESS_PRIMITIVE_TRIANGLES : TESS_PRIMITIVE_QUADS;
      s->info.tess.spacing = in->hs_spacing == 3 ? TESS_SPACING_FRACTIONAL_ODD : in->hs_spacing == 4 ? TESS_SPACING_FRACTIONAL_EVEN : TESS_SPACING_EQUAL;
      s->info.tess.ccw = in->hs_prim == 3;
      s->info.tess.point_mode = in->hs_prim == 1;
      s->info.tess.tcs_vertices_out = in->hs_cp;
   }

   if (stage == MESA_SHADER_TESS_CTRL) {
      hull(t, ph, nph);
   } else {
      run(t, in->code + 2, t->end);
      if (stage != MESA_SHADER_GEOMETRY)
         store_outputs(t);
   }

   s->info.clip_distance_array_size = t->nclip;
   s->info.cull_distance_array_size = t->ncull;
   s->info.num_textures = map->ntex;
   s->info.num_images = map->nimg;
   s->info.num_ssbos = map->nbuf;
   if (map->cbs) {
      s->info.num_ubos = util_last_bit(map->cbs);
      s->info.first_ubo_is_default_ubo = true;
      s->num_uniforms = map->cbs & 1 ? 4096 : 0;
   }
   map->shared_size = s->info.shared_size;
   for (unsigned k = 0; k < 3; k++)
      map->group[k] = s->info.workgroup_size[k];
   if (stage == MESA_SHADER_COMPUTE && s->info.workgroup_size[0] * s->info.workgroup_size[1] * s->info.workgroup_size[2] > 512)
      say(t, "sm5: a group of %ux%ux%u is more than the chip takes", s->info.workgroup_size[0], s->info.workgroup_size[1], s->info.workgroup_size[2]);

   nir_validate_shader(s, "sm5");
   FILE *f = in->dump ? fopen("C:/mwgpu/sm5.txt", "a") : NULL;
   if (f) {
      nir_print_shader(s, f);
      fclose(f);
   }
   if (t->has_ret)
      NIR_PASS_V(s, nir_lower_returns);
   NIR_PASS_V(s, nir_lower_vars_to_ssa);
   NIR_PASS_V(s, nir_lower_global_vars_to_local);
   NIR_PASS_V(s, nir_split_var_copies);
   NIR_PASS_V(s, nir_lower_var_copies);
   NIR_PASS_V(s, nir_lower_system_values);
   if (stage == MESA_SHADER_COMPUTE) {
      nir_lower_compute_system_values_options cs;
      memset(&cs, 0, sizeof cs);
      NIR_PASS_V(s, nir_lower_compute_system_values, &cs);
   }
   if (opt->lower_int64_options)
      NIR_PASS_V(s, nir_lower_int64);
   if (screen->finalize_nir)
      free(screen->finalize_nir(screen, s));
   nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
   s->info.num_images = map->nimg;
   s->info.num_textures = map->ntex;
   ralloc_free(t);
   return s;
}
