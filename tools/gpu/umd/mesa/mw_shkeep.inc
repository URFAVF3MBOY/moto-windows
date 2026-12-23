struct mw_sh_ent
{
   struct mw_sh_ent *next;
   UINT *code;
   uint32_t hash;
   unsigned refs;
   uint64_t when;
   Shader sh;
};
struct mw_sh_set
{
   struct mw_sh_ent *bucket[256];
   unsigned idle, limit;
   uint64_t clock;
};
extern "C" bool mw_is_dwm(void);

static uint32_t
mw_sh_hash(const UINT *code, unsigned type)
{
   uint32_t h = 2166136261u ^ type;
   for (UINT i = 0; i < code[1]; i++)
      h = (h ^ code[i]) * 16777619u;
   return h ^ h >> 15;
}

static void
mw_sh_free(struct pipe_context *pipe, struct mw_sh_ent *e)
{
   if (e->sh.type == PIPE_SHADER_FRAGMENT)
      pipe->delete_fs_state(pipe, e->sh.handle);
   else
      pipe->delete_vs_state(pipe, e->sh.handle);
   mw_tex_forget(e->sh.state.tokens);
   ureg_free_tokens(e->sh.state.tokens);
   free(e->code);
   free(e);
}

static bool
mw_sh_get(Device *dev, const UINT *code, unsigned type, Shader *out)
{
   out->mw_ent = NULL;
   if (!dev->mw_sh) {
      dev->mw_sh = (struct mw_sh_set *)calloc(1, sizeof(struct mw_sh_set));
      if (!dev->mw_sh)
         return false;
      if (!getenv("MW_NO_SHKEEP") && GetFileAttributesA("C:\\mwgpu\\shkeep.off") == INVALID_FILE_ATTRIBUTES)
         dev->mw_sh->limit = mw_is_dwm() ? 192 : 32;
   }
   struct mw_sh_set *s = dev->mw_sh;
   if (!s->limit || code[1] < 2)
      return false;
   const uint32_t h = mw_sh_hash(code, type);
   for (struct mw_sh_ent *e = s->bucket[h & 255]; e; e = e->next) {
      if (e->hash != h || e->sh.type != type || e->code[1] != code[1] || memcmp(e->code, code, code[1] * sizeof(UINT)))
         continue;
      if (!e->refs++)
         s->idle--;
      *out = e->sh;
      out->mw_ent = e;
      return true;
   }
   return false;
}

static void
mw_sh_add(Device *dev, const UINT *code, Shader *sh)
{
   struct mw_sh_set *s = dev->mw_sh;
   if (!s || !s->limit || code[1] < 2 || !sh->handle || !sh->state.tokens)
      return;
   struct mw_sh_ent *e = (struct mw_sh_ent *)calloc(1, sizeof(*e));
   if (!e)
      return;
   e->code = (UINT *)malloc(code[1] * sizeof(UINT));
   if (!e->code) {
      free(e);
      return;
   }
   memcpy(e->code, code, code[1] * sizeof(UINT));
   e->hash = mw_sh_hash(code, sh->type);
   e->refs = 1;
   e->sh = *sh;
   e->next = s->bucket[e->hash & 255];
   s->bucket[e->hash & 255] = e;
   sh->mw_ent = e;
}

static bool
mw_sh_drop(Device *dev, Shader *sh)
{
   struct mw_sh_set *s = dev->mw_sh;
   struct mw_sh_ent *e = sh->mw_ent;
   if (sh->type != PIPE_SHADER_VERTEX && sh->type != PIPE_SHADER_FRAGMENT)
      return false;
   if (!s || !e)
      return false;
   sh->mw_ent = NULL;
   if (--e->refs)
      return true;
   e->when = ++s->clock;
   if (++s->idle <= s->limit)
      return true;
   struct mw_sh_ent **old = NULL;
   for (unsigned i = 0; i < 256; i++)
      for (struct mw_sh_ent **p = &s->bucket[i]; *p; p = &(*p)->next)
         if (!(*p)->refs && (!old || (*p)->when < (*old)->when))
            old = p;
   if (old) {
      struct mw_sh_ent *g = *old;
      *old = g->next;
      s->idle--;
      mw_sh_free(dev->pipe, g);
   }
   return true;
}

void
mw_sh_end(Device *dev)
{
   struct mw_sh_set *s = dev->mw_sh;
   if (!s)
      return;
   for (unsigned i = 0; i < 256; i++)
      for (struct mw_sh_ent *e = s->bucket[i], *n; e; e = n) {
         n = e->next;
         mw_sh_free(dev->pipe, e);
      }
   free(s);
   dev->mw_sh = NULL;
}
