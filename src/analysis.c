#include "qcc/analysis.h"
#include <stdlib.h>
#include <string.h>

AnalysisCache *analysis_cache_new(void) {
  AnalysisCache *c = calloc(1, sizeof(*c));
  return c;
}

static void cache_reset(AnalysisCache *c) {
  if (!c)
    return;
  for (size_t i = 0; i < c->count; i++) {
    if (c->entries[i].destroy && c->entries[i].data)
      c->entries[i].destroy(c->entries[i].data);
    free((void *)c->entries[i].name);
  }
  free(c->entries);
  c->entries = NULL;
  c->count = 0;
  c->cap = 0;
  c->function = NULL;
  c->version = 0;
}

void analysis_cache_free(AnalysisCache *c) {
  if (!c)
    return;
  cache_reset(c);
  free(c);
}

static Analysis *cache_find(AnalysisCache *c, const char *name) {
  if (!c)
    return NULL;
  for (size_t i = 0; i < c->count; i++)
    if (c->entries[i].name && !strcmp(c->entries[i].name, name))
      return &c->entries[i];
  return NULL;
}

static Analysis *cache_add(AnalysisCache *c, const char *name) {
  Analysis *e;
  if (!c)
    return NULL;
  if (c->count == c->cap) {
    size_t ncap = c->cap ? c->cap * 2 : 4;
    Analysis *ne = realloc(c->entries, ncap * sizeof(*ne));
    if (!ne)
      return NULL;
    memset(ne + c->cap, 0, (ncap - c->cap) * sizeof(*ne));
    c->entries = ne;
    c->cap = ncap;
  }
  e = &c->entries[c->count++];
  e->name = strdup(name);
  e->data = NULL;
  e->version = 0;
  e->destroy = NULL;
  return e;
}

static AnalysisCache *ctx_cache(PassContext *ctx) {
  if (!ctx)
    return NULL;
  if (!ctx->analyses) {
    ctx->analyses = analysis_cache_new();
  }
  return (AnalysisCache *)ctx->analyses;
}

Cfg *ctx_cfg(PassContext *ctx) {
  AnalysisCache *c;
  Analysis *e;
  IrFunction *f;
  uint64_t ver;
  Cfg *cfg = NULL;

  if (!ctx || !ctx->function)
    return NULL;
  c = ctx_cache(ctx);
  if (!c)
    return NULL;
  f = ctx->function;
  ver = f->version;
  if (c->function != f || c->version != ver)
    cache_reset(c);
  c->function = f;
  c->version = ver;

  e = cache_find(c, "cfg");
  if (e && e->version == ver && e->data)
    return (Cfg *)e->data;
  if (!e)
    e = cache_add(c, "cfg");
  if (!e)
    return NULL;
  if (cfg_create(f, &cfg) != 0)
    return NULL;
  if (e->data && e->destroy)
    e->destroy(e->data);
  e->data = cfg;
  e->version = ver;
  e->destroy = (void (*)(void *))cfg_destroy;
  return cfg;
}

size_t *ctx_idom(PassContext *ctx) {
  AnalysisCache *c;
  Analysis *e;
  Cfg *cfg;
  size_t *idom = NULL;
  IrFunction *f;
  uint64_t ver;

  if (!ctx || !ctx->function)
    return NULL;
  c = ctx_cache(ctx);
  if (!c)
    return NULL;
  f = ctx->function;
  ver = f->version;
  if (c->function != f || c->version != ver)
    cache_reset(c);
  c->function = f;
  c->version = ver;

  e = cache_find(c, "idom");
  if (e && e->version == ver && e->data)
    return (size_t *)e->data;
  if (!e)
    e = cache_add(c, "idom");
  if (!e)
    return NULL;
  cfg = ctx_cfg(ctx);
  if (!cfg)
    return NULL;
  if (cfg_dominators(cfg, &idom) != 0)
    return NULL;
  if (e->data)
    free(e->data);
  e->data = idom;
  e->version = ver;
  e->destroy = free;
  return idom;
}

void *ctx_ssa(PassContext *ctx) {
  (void)ctx;
  return NULL;
}

void *ctx_liveness(PassContext *ctx) {
  (void)ctx;
  return NULL;
}