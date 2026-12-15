/*
 * Test-only probe: scans a translation unit into C99 preprocessing tokens
 * (phases 1-3), runs preprocessing (phase 4: directives and object-like
 * macro expansion), classifies the result as C tokens and prints one
 * `line:column class spelling` line per token.
 *
 * Newline markers are produced by the scanner but skipped here, so the printed
 * sequence is the complete token sequence of the file.  On a scan,
 * preprocessing or classification error the located diagnostic goes to stderr,
 * nothing is printed on stdout and the process exits with a positive status.
 */
#include <stdio.h>
#include <stdlib.h>

#include "qcc/lexer.h"
#include "qcc/preprocess.h"
#include "qcc/source.h"
#include "qcc/token.h"

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: pp_dump FILE\n");
    return 2;
  }

  Source* source = source_create(argv[1]);
  if (!source) {
    fprintf(stderr, "%s: error: cannot open file\n", argv[1]);
    return 1;
  }

  Lexer* lexer = lexer_create();
  if (!lexer) {
    fprintf(stderr, "%s: error: out of memory\n", argv[1]);
    source_destroy(source);
    return 1;
  }

  int status = lexer_scan_pp(lexer, source);
  if (status == 0)
    status = preprocess_run(lexer);
  if (status == 0)
    status = lexer_classify(lexer);
  if (status != 0) {
    lexer_destroy(lexer);
    source_destroy(source);
    return status > 0 ? status : 1;
  }

  for (const Token* tok = lexer_next_pp(lexer); tok; tok = lexer_next_pp(lexer)) {
    if (tok->kind == TOKEN_PP_NEWLINE)
      continue;
    printf("%d:%d %s %s\n",
      tok->line, tok->column, token_classname(tok->cclass), tok->spelling);
  }

  lexer_destroy(lexer);
  source_destroy(source);
  return 0;
}
