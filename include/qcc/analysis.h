#ifndef QCC_ANALYSIS_H_
#define QCC_ANALYSIS_H_

#include "qcc/cfg.h"
#include "qcc/llir.h"
#include "qcc/optimize.h"
#include "qcc/ssa.h"
#include <stddef.h>
#include <stdint.h>

typedef struct Analysis Analysis;
typedef struct AnalysisCache AnalysisCache;

AnalysisCache *analysis_cache_new(void);
void analysis_cache_free(AnalysisCache *c);

/* AnalysisCache accessors */
IrFunction *analysis_cache_function(const AnalysisCache *c);
uint64_t analysis_cache_version(const AnalysisCache *c);
void analysis_cache_set_function(AnalysisCache *c, IrFunction *f);
void analysis_cache_set_version(AnalysisCache *c, uint64_t v);
Analysis **analysis_cache_entries(AnalysisCache *c);
size_t *analysis_cache_count(AnalysisCache *c);
size_t *analysis_cache_cap(AnalysisCache *c);

/* Analysis accessors */
const char *analysis_name(const Analysis *a);
void *analysis_data(const Analysis *a);
uint64_t analysis_version(const Analysis *a);
void analysis_set_name(Analysis *a, const char *name);
void analysis_set_data(Analysis *a, void *data);
void analysis_set_version(Analysis *a, uint64_t v);
void analysis_set_destroy(Analysis *a, void (*destroy)(void *));

Cfg *ctx_cfg(PassContext *ctx);
size_t *ctx_idom(PassContext *ctx);
/* Immutable SSA analysis view, cached by (function, version) like ctx_cfg.
 * Returns NULL when there is no current function or analysis fails. */
const SsaView *ctx_ssa(PassContext *ctx);
void *ctx_liveness(PassContext *ctx);

#endif /* QCC_ANALYSIS_H_ */