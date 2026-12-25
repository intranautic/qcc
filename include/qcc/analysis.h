#ifndef QCC_ANALYSIS_H_
#define QCC_ANALYSIS_H_

#include "qcc/cfg.h"
#include "qcc/llir.h"
#include "qcc/optimize.h"
#include <stddef.h>
#include <stdint.h>

typedef struct Analysis {
  const char *name;
  void *data;
  uint64_t version;
  void (*destroy)(void *);
} Analysis;

typedef struct AnalysisCache {
  IrFunction *function;
  uint64_t version;
  Analysis *entries;
  size_t count;
  size_t cap;
} AnalysisCache;

AnalysisCache *analysis_cache_new(void);
void analysis_cache_free(AnalysisCache *c);

Cfg *ctx_cfg(PassContext *ctx);
size_t *ctx_idom(PassContext *ctx);
void *ctx_ssa(PassContext *ctx);
void *ctx_liveness(PassContext *ctx);

#endif /* QCC_ANALYSIS_H_ */