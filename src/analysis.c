#include "qcc/analysis.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PIMPL: struct definitions live here, not in the public header. */
struct Analysis {
  const char *name;
  void *data;
  uint64_t version;
  void (*destroy)(void *);
};

struct AnalysisCache {
  IrFunction *function;
  uint64_t version;
  Analysis *entries;
  size_t count;
  size_t cap;
};

struct PassContext {
  IrModule *module;
  IrFunction *function;
  void *analyses; /* AnalysisCache* or opaque */
  void *stats;
  int changed;
  int trace_passes;
};

/* PassContext construction / destruction */
PassContext *pass_context_new(IrModule *m) {
  PassContext *ctx = calloc(1, sizeof(*ctx));
  if (ctx)
    ctx->module = m;
  return ctx;
}

void pass_context_free(PassContext *ctx) {
  if (!ctx)
    return;
  if (ctx->analyses)
    analysis_cache_free((AnalysisCache *)ctx->analyses);
  free(ctx);
}

/* PassContext accessors */
IrModule *pass_context_module(const PassContext *ctx) {
  return ctx ? ctx->module : NULL;
}

IrFunction *pass_context_function(const PassContext *ctx) {
  return ctx ? ctx->function : NULL;
}

void pass_context_set_function(PassContext *ctx, IrFunction *f) {
  if (ctx)
    ctx->function = f;
}

int pass_context_changed(const PassContext *ctx) {
  return ctx ? ctx->changed : 0;
}

void pass_context_set_changed(PassContext *ctx, int v) {
  if (ctx)
    ctx->changed = v;
}

int pass_context_trace_enabled(const PassContext *ctx) {
  return ctx && ctx->trace_passes;
}

void pass_context_set_trace(PassContext *ctx, int enabled) {
  if (ctx)
    ctx->trace_passes = enabled != 0;
}

void ir_trace_printf(const char *format, ...) {
  va_list args;
  va_start(args, format);
  vfprintf(stderr, format, args);
  va_end(args);
  fputc('\n', stderr);
}

void *pass_context_analyses(const PassContext *ctx) {
  return ctx ? ctx->analyses : NULL;
}

void pass_context_set_analyses(PassContext *ctx, void *a) {
  if (ctx)
    ctx->analyses = a;
}

/* AnalysisCache accessors */
IrFunction *analysis_cache_function(const AnalysisCache *c) {
  return c ? c->function : NULL;
}

uint64_t analysis_cache_version(const AnalysisCache *c) {
  return c ? c->version : 0;
}

void analysis_cache_set_function(AnalysisCache *c, IrFunction *f) {
  if (c)
    c->function = f;
}

void analysis_cache_set_version(AnalysisCache *c, uint64_t v) {
  if (c)
    c->version = v;
}

Analysis **analysis_cache_entries(AnalysisCache *c) {
  return c ? &c->entries : NULL;
}

size_t *analysis_cache_count(AnalysisCache *c) {
  return c ? &c->count : NULL;
}

size_t *analysis_cache_cap(AnalysisCache *c) {
  return c ? &c->cap : NULL;
}

/* Analysis accessors */
const char *analysis_name(const Analysis *a) {
  return a ? a->name : NULL;
}

void *analysis_data(const Analysis *a) {
  return a ? a->data : NULL;
}

uint64_t analysis_version(const Analysis *a) {
  return a ? a->version : 0;
}

void analysis_set_name(Analysis *a, const char *name) {
  if (a)
    a->name = name;
}

void analysis_set_data(Analysis *a, void *data) {
  if (a)
    a->data = data;
}

void analysis_set_version(Analysis *a, uint64_t v) {
  if (a)
    a->version = v;
}

void analysis_set_destroy(Analysis *a, void (*destroy)(void *)) {
  if (a)
    a->destroy = destroy;
}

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

const SsaView *ctx_ssa(PassContext *ctx) {
  AnalysisCache *c;
  Analysis *e;
  IrFunction *f;
  uint64_t ver;
  SsaView *view = NULL;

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

  e = cache_find(c, "ssa");
  if (e && e->version == ver && e->data)
    return (const SsaView *)e->data;
  if (!e)
    e = cache_add(c, "ssa");
  if (!e)
    return NULL;
  if (ssa_analyze(f, &view) != 0)
    return NULL;
  if (e->data && e->destroy)
    e->destroy(e->data);
  e->data = view;
  e->version = ver;
  e->destroy = (void (*)(void *))ssa_view_free;
  return view;
}

void *ctx_liveness(PassContext *ctx) {
  (void)ctx;
  return NULL;
}
