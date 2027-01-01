#ifndef SOURCE_H_
#define SOURCE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef struct source Source;

/* one checkpoint of the logical-to-physical map: at `logical`, the logical
   character's physical span starts at `phys_start` and ends at `phys_end` */
typedef struct SourceSpan {
  size_t logical;
  size_t phys_start;
  size_t phys_end;
} SourceSpan;

struct source {
  bool is_ready;
  FILE *file;
  const char *path;
  char *contents;
  char *cursor;
  size_t size;
  int line;

  /* #line state (6.10.4p4), per source: the presumed line of the next
     logical line is its physical line plus `line_delta`, and `line_name`,
     when set, is the owned file rename diagnostics and __FILE__ report.
     `path` stays the borrowed opening name and is never renamed */
  int line_delta;
  char *line_name;
  int pragma_once;

  /* phase 1+2 translation of `contents` (C99 5.1.1.2), see source_translate */
  char *logical;         /* NUL terminated logical character sequence */
  size_t logical_size;   /* number of logical characters, excluding the NUL */
  bool logical_borrowed; /* logical aliases contents; do not free */
  SourceSpan *spans;     /* sorted by logical index; records where the
                            logical-to-physical mapping deviates from identity */
  size_t span_count;     /* number of checkpoints in `spans` */
  size_t *line_starts; /* offsets in `contents` of each physical line start */
  size_t line_count;   /* number of physical lines */
};

/* constructor/fill/destructor methods for source, fairly simple */
Source *source_create(const char *path);
Source *source_create_memory(const char *path, const char *text, size_t length);
int source_fill(Source *source);
void source_destroy(Source *source);
void source_dump(Source *source);

/*
 * Translate `contents` into the logical character sequence of C99 5.1.1.2
 * phases 1 and 2: normalize line endings, replace trigraphs, then delete every
 * backslash-newline splice exactly once.  The logical-to-physical mapping is
 * kept as a checkpoint list (`spans`) consulted via `source_phys_start` and
 * `source_phys_end`; a file that needs no edit borrows `contents` as
 * `logical`.  Idempotent; returns 0 on success and -1 on failure.
 */
int source_translate(Source *source);

/* map a physical byte offset in `contents` to a 1-based line and column */
void source_position(Source *source, size_t offset, int *line, int *column);

/*
 * Map a logical character index to its physical byte span in `contents`:
 * `source_phys_start` is the offset of the first byte, `source_phys_end` the
 * offset just past the last byte.  `logical >= logical_size` maps to the
 * end-of-file sentinel `source->size`.
 */
size_t source_phys_start(Source *source, size_t logical);
size_t source_phys_end(Source *source, size_t logical);

/*
 * Resolve a quoted #include operand (6.10.2p2): `filename` relative to the
 * directory of `includer_path`.  Returns an owned malloc'd path the caller
 * must free, or NULL when out of memory.
 */
char *source_resolve_quoted(const char *includer_path, const char *filename);

/*
 * Legacy located diagnostic: `path:line:column: error: message` on stderr.
 * `line` is a physical line; any active #line mapping is applied and the
 * diagnostic shares the central rendering path.  Always returns 1 so
 * callers can `return source_error(...)`.
 */
int source_error(Source *source, int line, int column, const char *fmt, ...);
#endif // SOURCE_H_
