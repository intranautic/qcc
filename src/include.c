/*
 * Quoted #include processing (C99 6.10.2): a header named by
 * #include "name" is resolved against the directory of the including
 * file, scanned and preprocessed recursively on the same lexer, and its
 * preprocessed token stream is spliced in place of the directive line.
 * The splice is resolved by include_splice, which the classifier runs on
 * the installed stream, so the unit compiler and the pp_dump probe share
 * one path.
 */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/path.h"
#include "qcc/preprocess.h"

/* Built-in compatibility header used when a program includes
 * <stdatomic.h>; its macros lower directly to qcc atomic builtins. */
static const char builtin_stdatomic[] =
  "#ifndef _STDATOMIC_H\n"
  "#define _STDATOMIC_H\n"
  "\n"
  "/* QCC built-in compatible <stdatomic.h>: atomics compile to ordinary\n"
  "   single-location loads, stores, and compare-exchange loops. */\n"
  "\n"
  "typedef enum {\n"
  "  memory_order_relaxed = 0,\n"
  "  memory_order_consume = 1,\n"
  "  memory_order_acquire = 2,\n"
  "  memory_order_release = 3,\n"
  "  memory_order_acq_rel = 4,\n"
  "  memory_order_seq_cst = 5\n"
  "} memory_order;\n"
  "\n"
  "typedef _Atomic _Bool atomic_bool;\n"
  "typedef _Atomic char atomic_char;\n"
  "typedef _Atomic signed char atomic_schar;\n"
  "typedef _Atomic unsigned char atomic_uchar;\n"
  "typedef _Atomic short atomic_short;\n"
  "typedef _Atomic unsigned short atomic_ushort;\n"
  "typedef _Atomic int atomic_int;\n"
  "typedef _Atomic unsigned int atomic_uint;\n"
  "typedef _Atomic long atomic_long;\n"
  "typedef _Atomic unsigned long atomic_ulong;\n"
  "typedef _Atomic long long atomic_llong;\n"
  "typedef _Atomic unsigned long long atomic_ullong;\n"
  "typedef _Atomic unsigned short atomic_char16_t;\n"
  "typedef _Atomic unsigned int atomic_char32_t;\n"
  "typedef _Atomic int atomic_wchar_t;\n"
  "typedef _Atomic signed char atomic_int_least8_t;\n"
  "typedef _Atomic unsigned char atomic_uint_least8_t;\n"
  "typedef _Atomic short atomic_int_least16_t;\n"
  "typedef _Atomic unsigned short atomic_uint_least16_t;\n"
  "typedef _Atomic int atomic_int_least32_t;\n"
  "typedef _Atomic unsigned int atomic_uint_least32_t;\n"
  "typedef _Atomic long atomic_int_least64_t;\n"
  "typedef _Atomic unsigned long atomic_uint_least64_t;\n"
  "typedef _Atomic signed char atomic_int_fast8_t;\n"
  "typedef _Atomic unsigned char atomic_uint_fast8_t;\n"
  "typedef _Atomic long atomic_int_fast16_t;\n"
  "typedef _Atomic unsigned long atomic_uint_fast16_t;\n"
  "typedef _Atomic long atomic_int_fast32_t;\n"
  "typedef _Atomic unsigned long atomic_uint_fast32_t;\n"
  "typedef _Atomic long atomic_int_fast64_t;\n"
  "typedef _Atomic unsigned long atomic_uint_fast64_t;\n"
  "typedef _Atomic long atomic_intptr_t;\n"
  "typedef _Atomic unsigned long atomic_uintptr_t;\n"
  "typedef _Atomic unsigned long atomic_size_t;\n"
  "typedef _Atomic long atomic_ptrdiff_t;\n"
  "typedef _Atomic long atomic_intmax_t;\n"
  "typedef _Atomic unsigned long atomic_uintmax_t;\n"
  "typedef unsigned char atomic_flag;\n"
  "\n"
  "#define ATOMIC_VAR_INIT(VALUE) (VALUE)\n"
  "#define ATOMIC_FLAG_INIT 0\n"
  "#define ATOMIC_BOOL_LOCK_FREE 2\n"
  "#define ATOMIC_CHAR_LOCK_FREE 2\n"
  "#define ATOMIC_CHAR16_T_LOCK_FREE 2\n"
  "#define ATOMIC_CHAR32_T_LOCK_FREE 2\n"
  "#define ATOMIC_WCHAR_T_LOCK_FREE 2\n"
  "#define ATOMIC_SHORT_LOCK_FREE 2\n"
  "#define ATOMIC_INT_LOCK_FREE 2\n"
  "#define ATOMIC_LONG_LOCK_FREE 2\n"
  "#define ATOMIC_LLONG_LOCK_FREE 2\n"
  "#define ATOMIC_POINTER_LOCK_FREE 2\n"
  "\n"
  "#define atomic_init(PTR, VAL) __qcc_atomic_store((PTR), (VAL))\n"
  "#define atomic_load(PTR) __qcc_atomic_load((PTR), memory_order_seq_cst)\n"
  "#define atomic_load_explicit(PTR, MO) __qcc_atomic_load((PTR), (MO))\n"
  "#define atomic_store(PTR, VAL) __qcc_atomic_store((PTR), (VAL), memory_order_seq_cst)\n"
  "#define atomic_store_explicit(PTR, VAL, MO) __qcc_atomic_store((PTR), (VAL), (MO))\n"
  "#define atomic_exchange(PTR, VAL) __qcc_atomic_exchange((PTR), (VAL), memory_order_seq_cst)\n"
  "#define atomic_exchange_explicit(PTR, VAL, MO) __qcc_atomic_exchange((PTR), (VAL), (MO))\n"
  "#define atomic_compare_exchange_strong(PTR, VAL, DES) __qcc_atomic_compare_exchange((PTR), (VAL), (DES), memory_order_seq_cst, memory_order_seq_cst)\n"
  "#define atomic_compare_exchange_strong_explicit(PTR, VAL, DES, SUC, FAIL) __qcc_atomic_compare_exchange((PTR), (VAL), (DES), (SUC), (FAIL))\n"
  "#define atomic_compare_exchange_weak(PTR, VAL, DES) __qcc_atomic_compare_exchange((PTR), (VAL), (DES), memory_order_seq_cst, memory_order_seq_cst)\n"
  "#define atomic_compare_exchange_weak_explicit(PTR, VAL, DES, SUC, FAIL) __qcc_atomic_compare_exchange((PTR), (VAL), (DES), (SUC), (FAIL))\n"
  "#define atomic_fetch_add(PTR, VAL) __qcc_atomic_fetch_add((PTR), (VAL), memory_order_seq_cst)\n"
  "#define atomic_fetch_add_explicit(PTR, VAL, MO) __qcc_atomic_fetch_add((PTR), (VAL), (MO))\n"
  "#define atomic_fetch_sub(PTR, VAL) __qcc_atomic_fetch_sub((PTR), (VAL), memory_order_seq_cst)\n"
  "#define atomic_fetch_sub_explicit(PTR, VAL, MO) __qcc_atomic_fetch_sub((PTR), (VAL), (MO))\n"
  "#define atomic_fetch_or(PTR, VAL) __qcc_atomic_fetch_or((PTR), (VAL), memory_order_seq_cst)\n"
  "#define atomic_fetch_or_explicit(PTR, VAL, MO) __qcc_atomic_fetch_or((PTR), (VAL), (MO))\n"
  "#define atomic_fetch_xor(PTR, VAL) __qcc_atomic_fetch_xor((PTR), (VAL), memory_order_seq_cst)\n"
  "#define atomic_fetch_xor_explicit(PTR, VAL, MO) __qcc_atomic_fetch_xor((PTR), (VAL), (MO))\n"
  "#define atomic_fetch_and(PTR, VAL) __qcc_atomic_fetch_and((PTR), (VAL), memory_order_seq_cst)\n"
  "#define atomic_fetch_and_explicit(PTR, VAL, MO) __qcc_atomic_fetch_and((PTR), (VAL), (MO))\n"
  "#define atomic_thread_fence(MO) __qcc_atomic_thread_fence((MO))\n"
  "#define atomic_signal_fence(MO) __qcc_atomic_signal_fence((MO))\n"
  "#define atomic_is_lock_free(OBJ) __qcc_atomic_is_lock_free((OBJ))\n"
  "#define atomic_flag_test_and_set(PTR) __qcc_atomic_flag_test_and_set((PTR))\n"
  "#define atomic_flag_test_and_set_explicit(PTR, MO) __qcc_atomic_flag_test_and_set((PTR))\n"
  "#define atomic_flag_clear(PTR) __qcc_atomic_flag_clear((PTR))\n"
  "#define atomic_flag_clear_explicit(PTR, MO) __qcc_atomic_flag_clear((PTR))\n"
  "#define kill_dependency(Y) (Y)\n"
  "\n"
  "#endif\n";

/* The conditional-group state lives in directive.c; this task's file
   list is closed, so the hooks are declared here, like the driver in
   preprocess.c declares its own.  The #line adjustment is per-Source
   state (source->line_delta, 6.10.4p4): a fresh header starts at 0 and
   the includer keeps its own. */
extern bool conditional_active(void);
extern int conditional_balance(Source* source, size_t base);
extern size_t conditional_depth(void);

/* the include stack of 6.10.2p4 (64 levels, like the cond stack) */
#define INCLUDE_DEPTH_MAX ((size_t)64)

/*
 * The #line adjustment (6.10.4p4) is applied after expansion has fixed
 * the use-site locations: every token copied since `first` reports its
 * line shifted by `delta`.  Mirrors the driver in preprocess.c.
 */
static void apply_line_delta(PpTokenList* out, size_t first, int delta) {
  if (delta == 0)
    return;
  for (size_t k = first; k < out->count; ++k) {
    out->items[k]->line += delta;
    out->items[k]->end_line += delta;
  }
}

/*
 * Replace the token whose origin matches a pending record's marker with
 * the record's items followed by that token itself: the enclosing driver
 * clones the directive line's newline only after include_process has
 * marked it, so exactly one such token exists per record.  Consumed
 * records are unlinked and freed (their items move into `items`);
 * records whose marker is not present stay in the list, anchored in an
 * enclosing stream.  Returns 0 on success, a positive status after a
 * located diagnostic and -1 on a programming error.
 */
static int splice_pending_into(Lexer* lexer, Token*** items, size_t* count) {
  bool spliced = true;
  while (spliced) {
    spliced = false;
    struct include_pending** link = &lexer->pending;
    while (*link) {
      struct include_pending* record = *link;
      size_t at = *count;
      for (size_t k = 0; k < *count; ++k) {
        if ((*items)[k]->origin == record->marker) {
          at = k;
          break;
        }
      }
      if (at == *count) {
        /* not anchored in this stream */
        link = &record->next;
        continue;
      }

      /* prefix + header stream + the marked newline + suffix */
      size_t total = *count + record->count;
      Token** merged = malloc((total ? total : 1) * sizeof *merged);
      if (!merged)
        return pp_located_error(lexer->pp_source, (*items)[at],
          "out of memory while splicing includes");
      memcpy(merged, *items, at * sizeof *merged);
      memcpy(merged + at, record->items, record->count * sizeof *merged);
      merged[at + record->count] = (*items)[at];
      memcpy(merged + at + record->count + 1, *items + at + 1,
        (*count - at - 1) * sizeof *merged);
      free(*items);
      free(record->items);
      *link = record->next;
      free(record);
      *items = merged;
      *count = total;
      /* indexes shifted: restart the walk over the records */
      spliced = true;
      break;
    }
  }
  return 0;
}

int include_splice(Lexer* lexer) {
  if (!lexer)
    return -1;
  return splice_pending_into(lexer, &lexer->pp_tokens, &lexer->pp_count);
}

int include_process(Lexer* lexer, Source* includer, const Token* directive,
  const char* filename, int angled) {
  if (!lexer || !includer || !directive || !filename)
    return -1;

  if (lexer->include_depth >= INCLUDE_DEPTH_MAX)
    return pp_located_error(includer, directive, "include nesting too deep");

  /* Search order: quoted includes check the including file's directory;
     then both forms walk -I directories in order and finally the default
     system directories.  The winning path is owned by the lexer until its
     teardown, after every Source that borrowed it is gone. */
  Source* header = NULL;
  char* path = NULL;
  if (!angled) {
    path = source_resolve_quoted(includer->path, filename);
    if (!path)
      return pp_located_error(includer, directive,
        "out of memory while including");
    header = source_create(path);
    if (!header) {
      free(path);
      path = NULL;
    }
  }

  if (!header && filename && strcmp(filename, "stdatomic.h") == 0) {
    path = strdup("<qcc>/stdatomic.h");
    if (!path)
      return pp_located_error(includer, directive,
        "out of memory while including");
    header = source_create_memory(path, builtin_stdatomic,
      sizeof builtin_stdatomic - 1);
  }

  if (!header && filename &&
      (!strcmp(filename, "immintrin.h") || !strcmp(filename, "xmmintrin.h") ||
       !strcmp(filename, "emmintrin.h") || !strcmp(filename, "pmmintrin.h") ||
       !strcmp(filename, "mmintrin.h") || !strcmp(filename, "mm3dnow.h") ||
       !strcmp(filename, "x86intrin.h") || !strcmp(filename, "intrin.h"))) {
    path = strdup("<qcc>/intrinsics.h");
    if (!path)
      return pp_located_error(includer, directive,
        "out of memory while including");
    header = source_create_memory(path, "\n", 1);
  }

  if (!header && lexer->config) {
    const Config* config = lexer->config;
    size_t i;

#define SEARCH_CONF_DIRS(list, count) \
    for (i = 0; i < (count) && !header; i++) { \
      const char* dir = (list)[i]; \
      if (!dir || !*dir) \
        continue; \
      path = path_join(dir, filename); \
      if (!path) \
        return pp_located_error(includer, directive, \
          "out of memory while including"); \
      header = source_create(path); \
      if (!header) { \
        free(path); \
        path = NULL; \
      } \
    }

    if (!angled)
      SEARCH_CONF_DIRS(config->quote_paths, config->quote_count)
    SEARCH_CONF_DIRS(config->include_paths, config->include_count)
    SEARCH_CONF_DIRS(config->isystem_paths, config->isystem_count)
    if (!config->no_std_inc)
      SEARCH_CONF_DIRS(config->system_include_paths,
        config->system_include_count)
    SEARCH_CONF_DIRS(config->idirafter_paths, config->idirafter_count)
#undef SEARCH_CONF_DIRS
  }

  if (!header)
    return pp_located_error(includer, directive,
      "cannot find include file");

  if (list_fpush(&lexer->include_paths, path) != 0) {
    free(path);
    source_destroy(header);
    return pp_located_error(includer, directive,
      "out of memory while including");
  }
  /* the lexer owns the header: sources outlive the tokens that borrow
     them, so exactly one owner frees it in lexer_destroy */
  if (lexer_register(lexer, header) != 0) {
    source_destroy(header);
    return pp_located_error(includer, directive,
      "out of memory while including");
  }

  ++lexer->include_depth;

  /* the header is scanned and preprocessed on the same lexer fields:
     eval_condition bounds #if at pp_count and handle_line reads
     pp_count, so both must look at the header scan while it runs */
  Token** saved_tokens = lexer->pp_tokens;
  size_t saved_count = lexer->pp_count;
  size_t saved_capacity = lexer->pp_capacity;
  size_t saved_index = lexer->pp_index;
  Source* saved_source = lexer->pp_source;
  lexer->pp_tokens = NULL;
  lexer->pp_count = 0;
  lexer->pp_capacity = 0;
  lexer->pp_index = 0;
  lexer->pp_source = NULL;

  size_t saved_cond_depth = conditional_depth();

  int status = lexer_scan_pp(lexer, header);
  PpTokenList out = { NULL, 0, 0 };

  if (status == 0) {
    /* mirrors preprocess_run line by line, without clearing the macro
       table: macro state flows between the includer and the header, and
       nested #include recurses through directive_handle */
    Token** toks = lexer->pp_tokens;
    size_t count = lexer->pp_count;

    for (size_t i = 0; i < count;) {
      const Token* tok = toks[i];
      if (tok->kind == TOKEN_PP_NEWLINE) {
        size_t first = out.count;
        Token* copy = macro_token_clone(tok);
        if (!copy || pp_token_list_push(&out, copy) != 0) {
          token_destroy(copy);
          status = pp_located_error(header, tok,
            "out of memory while preprocessing");
          break;
        }
        apply_line_delta(&out, first, header->line_delta);
        ++i;
        continue;
      }

      size_t end = i;
      while (end < count && toks[end]->kind != TOKEN_PP_NEWLINE)
        ++end;

      if (pp_is_hash_token(tok) && tok->line_start) {
        /* the directive line itself keeps the numbering in force before
           it; a #line moves only the lines that follow */
        int delta = header->line_delta;
        status = directive_handle(lexer, header, toks, i, end);
        if (status == -1)
          status = pp_located_error(header, tok,
            "out of memory while preprocessing");
        if (status != 0)
          break;
        /* the newline of a directive line is kept, so lines stay
           separated; the clone picks up the origin include_process
           records its header under */
        if (end < count) {
          Token* copy = macro_token_clone(toks[end]);
          if (!copy || pp_token_list_push(&out, copy) != 0) {
            token_destroy(copy);
            status = pp_located_error(header, tok,
              "out of memory while preprocessing");
            break;
          }
          apply_line_delta(&out, out.count - 1, delta);
        }
        i = end + 1;
      } else if (!conditional_active()) {
        /* a line inside a skipped group is dropped without expansion;
           only its newline is kept, so lines stay separated (6.10.1p6) */
        if (end < count) {
          size_t first = out.count;
          Token* copy = macro_token_clone(toks[end]);
          if (!copy || pp_token_list_push(&out, copy) != 0) {
            token_destroy(copy);
            status = pp_located_error(header, tok,
              "out of memory while preprocessing");
            break;
          }
          apply_line_delta(&out, first, header->line_delta);
        }
        i = end + 1;
      } else {
        size_t first = out.count;
        size_t next = i;
        int expanded = expand_range(lexer, toks, i, count, NULL, &out, &next, 0,
          NULL);
        if (expanded == -1) {
          status = pp_located_error(header, tok,
            "out of memory while expanding macros");
          break;
        }
        if (expanded > 0) {
          status = expanded;
          break;
        }
        apply_line_delta(&out, first, header->line_delta);
        i = next;
      }
    }
  }

  if (status == 0)
    /* the raw scan is still alive here for the opener locations */
    status = conditional_balance(header, saved_cond_depth);

  if (status == 0)
    /* headers included by this one anchored their streams in `out` */
    status = splice_pending_into(lexer, &out.items, &out.count);

  /* the raw header scan dies before the enclosing state is put back; the
     stream in `out` holds its own clones */
  for (size_t k = 0; k < lexer->pp_count; ++k)
    token_destroy(lexer->pp_tokens[k]);
  free(lexer->pp_tokens);
  lexer->pp_tokens = NULL;
  lexer->pp_count = 0;
  lexer->pp_capacity = 0;
  lexer->pp_index = 0;

  lexer->pp_tokens = saved_tokens;
  lexer->pp_count = saved_count;
  lexer->pp_capacity = saved_capacity;
  lexer->pp_index = saved_index;
  lexer->pp_source = saved_source;

  --lexer->include_depth;

  if (status != 0) {
    pp_token_list_destroy(&out);
    return status;
  }

  /* record the header stream: the enclosing driver marks the newline of
     the directive line with this header's origin, and include_splice
     replaces that newline with `out` followed by the newline itself */
  struct include_pending* record = malloc(sizeof *record);
  if (!record) {
    pp_token_list_destroy(&out);
    return pp_located_error(includer, directive, "out of memory while including");
  }
  record->marker = header;
  record->items = out.items;
  record->count = out.count;
  record->next = lexer->pending;
  lexer->pending = record;
  return 0;
}
