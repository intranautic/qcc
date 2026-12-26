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
  AnalysisRegistry *analysis_registry;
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

AnalysisRegistry *pass_context_analysis_registry(const PassContext *ctx) {
  return ctx ? ctx->analysis_registry : NULL;
}

void pass_context_set_analysis_registry(PassContext *ctx, AnalysisRegistry *r) {
  if (ctx)
    ctx->analysis_registry = r;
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

/* ------------------------------------------------------------------ */
/* AnalysisRegistry                                                    */
/* ------------------------------------------------------------------ */

AnalysisRegistry *analysis_registry_new(void) {
  AnalysisRegistry *r = calloc(1, sizeof(*r));
  return r;
}

int analysis_registry_init(AnalysisRegistry *r) {
  if (!r)
    return -1;
  r->entries = NULL;
  r->count = r->cap = 0;
  return 0;
}

void analysis_registry_release(AnalysisRegistry *r) {
  if (!r)
    return;
  for (size_t i = 0; i < r->count; i++)
    free(r->entries[i].name);
  free(r->entries);
  r->entries = NULL;
  r->count = r->cap = 0;
}

void analysis_registry_free(AnalysisRegistry *r) {
  if (!r)
    return;
  analysis_registry_release(r);
  free(r);
}

int analysis_registry_add(AnalysisRegistry *r, const char *name, analysis_run_t run) {
  if (!r || !name || !*name || !run)
    return -1;
  if (analysis_registry_find(r, name))
    return -1;
  if (r->count == r->cap) {
    size_t cap = r->cap ? r->cap * 2 : 8;
    AnalysisEntry *grown;
    if (cap <= r->cap)
      return -1;
    grown = realloc(r->entries, cap * sizeof(*grown));
    if (!grown)
      return -1;
    memset(grown + r->cap, 0, (cap - r->cap) * sizeof(*grown));
    r->entries = grown;
    r->cap = cap;
  }
  r->entries[r->count].name = strdup(name);
  if (!r->entries[r->count].name)
    return -1;
  r->entries[r->count].run = run;
  r->count++;
  return 0;
}

const AnalysisEntry *analysis_registry_find(const AnalysisRegistry *r, const char *name) {
  if (!r || !name)
    return NULL;
  for (size_t i = 0; i < r->count; i++)
    if (r->entries[i].name && !strcmp(r->entries[i].name, name))
      return &r->entries[i];
  return NULL;
}

const char *analysis_entry_name(const AnalysisEntry *e) {
  return e ? e->name : NULL;
}

analysis_run_t analysis_entry_run(const AnalysisEntry *e) {
  return e ? e->run : NULL;
}

/* Built-in analysis runners. */
static void *analysis_run_cfg(PassContext *ctx, IrFunction *f, void (**destroy)(void *)) {
  Cfg *cfg = NULL;
  (void)ctx;
  if (cfg_create(f, &cfg) != 0)
    return NULL;
  if (destroy)
    *destroy = (void (*)(void *))cfg_destroy;
  return cfg;
}

/* Taking the address of libc `free` would emit a PC32 relocation against
 * an undefined symbol, which cannot link into a PIE executable; a local
 * wrapper resolves inside this translation unit like cfg_destroy below. */
static void analysis_free_idom(void *p) { free(p); }

static void *analysis_run_idom(PassContext *ctx, IrFunction *f, void (**destroy)(void *)) {
  Cfg *cfg;
  size_t *idom = NULL;
  (void)f;
  cfg = ctx_cfg(ctx);
  if (!cfg)
    return NULL;
  if (cfg_dominators(cfg, &idom) != 0)
    return NULL;
  if (destroy)
    *destroy = analysis_free_idom;
  return idom;
}

static void *analysis_run_ssa(PassContext *ctx, IrFunction *f, void (**destroy)(void *)) {
  SsaView *view = NULL;
  (void)ctx;
  if (ssa_analyze(f, &view) != 0)
    return NULL;
  if (destroy)
    *destroy = (void (*)(void *))ssa_view_free;
  return view;
}

static void *analysis_run_liveness(PassContext *ctx, IrFunction *f, void (**destroy)(void *)) {
  (void)ctx;
  (void)f;
  if (destroy)
    *destroy = NULL;
  return NULL;
}

int analysis_register_defaults(AnalysisRegistry *r) {
  if (!r)
    return -1;
  analysis_registry_add(r, "cfg", analysis_run_cfg);
  analysis_registry_add(r, "idom", analysis_run_idom);
  analysis_registry_add(r, "ssa", analysis_run_ssa);
  analysis_registry_add(r, "liveness", analysis_run_liveness);
  return 0;
}

int analysis_registry_register_defaults(AnalysisRegistry *r) {
  return analysis_register_defaults(r);
}

int analysis_registry_add_defaults(AnalysisRegistry *r) {
  return analysis_register_defaults(r);
}

static AnalysisRegistry *default_registry = NULL;

AnalysisRegistry *analysis_registry_default(void) {
  if (!default_registry) {
    default_registry = analysis_registry_new();
    if (default_registry)
      analysis_register_defaults(default_registry);
  }
  return default_registry;
}

void *analysis_registry_get(AnalysisRegistry *r, PassContext *ctx, const char *name) {
  AnalysisCache *c;
  Analysis *e;
  IrFunction *f;
  uint64_t ver;
  AnalysisRegistry *reg = r;
  const AnalysisEntry *entry;

  if (!ctx || !ctx->function || !name)
    return NULL;
  if (!reg)
    reg = pass_context_analysis_registry(ctx);
  if (!reg)
    reg = analysis_registry_default();
  if (!reg)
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

  e = cache_find(c, name);
  if (e && e->version == ver)
    return e->data;
  if (!e)
    e = cache_add(c, name);
  if (!e)
    return NULL;

  entry = analysis_registry_find(reg, name);
  if (!entry || !entry->run)
    return NULL;

  {
    void (*destroy)(void *) = NULL;
    void *data = entry->run(ctx, f, &destroy);
    if (e->data && e->destroy)
      e->destroy(e->data);
    e->data = data;
    e->version = ver;
    e->destroy = destroy;
    return data;
  }
}

Cfg *ctx_cfg(PassContext *ctx) {
  return (Cfg *)analysis_registry_get(NULL, ctx, "cfg");
}

size_t *ctx_idom(PassContext *ctx) {
  return (size_t *)analysis_registry_get(NULL, ctx, "idom");
}

const SsaView *ctx_ssa(PassContext *ctx) {
  return (const SsaView *)analysis_registry_get(NULL, ctx, "ssa");
}

void *ctx_liveness(PassContext *ctx) {
  return analysis_registry_get(NULL, ctx, "liveness");
}
