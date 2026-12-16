#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <time.h>

#include "qcc/qcc.h"
#include "qcc/ir_emit.h"
#include "qcc/toolchain.h"

static int copy_file(const char *src, const char *dst) {
  FILE *in = NULL, *out = NULL;
  char buf[8192];
  size_t n;
  char *tmp;
  int status = 1;

  tmp = (char *)malloc(strlen(dst) + 40);
  if (!tmp)
    return 1;
  snprintf(tmp, strlen(dst) + 40, "%s.qcc.%ld.tmp", dst, (long)getpid());
  in = fopen(src, "rb");
  if (!in) {
    fprintf(stderr, "qcc: error: cannot open '%s': %s\n", src,
      strerror(errno));
    free(tmp);
    return 1;
  }
  out = fopen(tmp, "wb");
  if (!out) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
      strerror(errno));
    fclose(in);
    free(tmp);
    return 1;
  }
  while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
    if (fwrite(buf, 1, n, out) != n) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
        strerror(errno));
      goto done;
    }
  }
  if (ferror(in)) {
    fprintf(stderr, "qcc: error: cannot read '%s': %s\n", src,
      strerror(errno));
    goto done;
  }
  if (fclose(out) != 0) {
    out = NULL;
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
      strerror(errno));
    goto done;
  }
  out = NULL;
  if (rename(tmp, dst) != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", dst,
      strerror(errno));
    goto done;
  }
  status = 0;
done:
  if (in)
    fclose(in);
  if (out) {
    fclose(out);
    unlink(tmp);
  }
  if (status != 0)
    unlink(tmp);
  free(tmp);
  return status;
}

static void remove_dir_contents(const char *dir) {
  DIR *d = opendir(dir);
  struct dirent *ent;

  if (!d)
    return;
  while ((ent = readdir(d)) != NULL) {
    char path[4096];
    if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
      continue;
    snprintf(path, sizeof path, "%s/%s", dir, ent->d_name);
    unlink(path);
  }
  closedir(d);
  rmdir(dir);
}

static char *output_path_for(const Config *config, const char *input,
  const char *suffix) {
  const char *base = strrchr(input, '/');
  const char *dot;
  size_t stem_len;
  char *out;

  if (config->output)
    return strdup(config->output);
  base = base ? base + 1 : input;
  dot = strrchr(base, '.');
  stem_len = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
  out = (char *)malloc(stem_len + strlen(suffix) + 1);
  if (!out)
    return NULL;
  memcpy(out, base, stem_len);
  strcpy(out + stem_len, suffix);
  return out;
}

static char *stem_name(const char *input) {
  const char *base = strrchr(input, '/');
  const char *dot;
  size_t len;
  char *out;

  base = base ? base + 1 : input;
  dot = strrchr(base, '.');
  len = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
  out = (char *)malloc(len + 1);
  if (!out)
    return NULL;
  memcpy(out, base, len);
  out[len] = '\0';
  return out;
}

static int make_temp_dir(char *buf, size_t cap) {
  const char *tmp = getenv("TMPDIR");
  size_t len;

  if (!tmp || !*tmp)
    tmp = "/tmp";
  len = strlen(tmp);
  if (len + 20 >= cap) {
    fprintf(stderr, "qcc: error: temporary directory path too long\n");
    return -1;
  }
  if (tmp[len - 1] == '/')
    snprintf(buf, cap, "%sqcc-XXXXXX", tmp);
  else
    snprintf(buf, cap, "%s/qcc-XXXXXX", tmp);
  if (!mkdtemp(buf)) {
    fprintf(stderr, "qcc: error: cannot create temporary directory: %s\n",
      strerror(errno));
    return -1;
  }
  return 0;
}

static int preprocess_file(const Config *config, const char *file);
static int compile_file(const Config *config, const char *file);

static int compile_to_ir(Unit *unit) {
  int status;

  status = unit_compile(unit);
  if (status != 0)
    return status > 0 ? status : 1;
  status = unit_lower(unit);
  if (status != 0)
    return status > 0 ? status : 1;
  return 0;
}

static int dump_ir(const Config *config, Unit *unit, const char *file) {
  char *outpath = NULL;
  char *tmp = NULL;
  FILE *out = stdout;
  int status = 1;

  (void)file;
  if (config->output) {
    outpath = strdup(config->output);
    if (!outpath) {
      fprintf(stderr, "qcc: error: out of memory\n");
      return 1;
    }
    tmp = (char *)malloc(strlen(outpath) + 40);
    if (!tmp) {
      free(outpath);
      fprintf(stderr, "qcc: error: out of memory\n");
      return 1;
    }
    snprintf(tmp, strlen(outpath) + 40, "%s.qcc.%ld.tmp", outpath,
      (long)getpid());
    out = fopen(tmp, "wb");
    if (!out) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
        strerror(errno));
      free(tmp);
      free(outpath);
      return 1;
    }
  }
  if (ir_dump(unit->ir, out) != 0) {
    fprintf(stderr, "qcc: error: cannot emit IR\n");
    if (out != stdout)
      fclose(out);
    goto done;
  }
  if (out != stdout) {
    if (fclose(out) != 0) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
        strerror(errno));
      goto done;
    }
    if (rename(tmp, outpath) != 0) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
        strerror(errno));
      goto done;
    }
  }
  status = 0;
done:
  if (status != 0 && tmp)
    unlink(tmp);
  free(tmp);
  free(outpath);
  return status;
}

static void print_command(char **args, int quote) {
  for (size_t i = 0; args[i]; i++) {
    if (i) fputc(' ', stderr);
    if (quote) fputc('"', stderr);
    for (const char *p = args[i]; *p; p++) {
      if (quote && (*p == '"' || *p == '\\'))
        fputc('\\', stderr);
      fputc(*p, stderr);
    }
    if (quote) fputc('"', stderr);
  }
  fputc('\n', stderr);
}

static int run_tool(const Config *config, char **args) {
  struct timespec start, end;
  if (config->verbose || config->dry_run)
    print_command(args, config->dry_run);
  if (config->dry_run)
    return 0;
  if (config->timing)
    clock_gettime(CLOCK_MONOTONIC, &start);
  int code = tool_run(args);
  if (config->timing) {
    clock_gettime(CLOCK_MONOTONIC, &end);
    fprintf(stderr, "# %s %.6fs\n", args[0],
      (double)(end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9);
  }
  return config->pass_exit_codes ? code : code != 0;
}

/* QBE is a QCC component, so GCC cannot locate it for us. */
static char *find_program(const char *name, const char *paths) {
  if (!paths || strchr(name, '/'))
    return NULL;
  const char *dir = paths;
  for (;;) {
    size_t len = strcspn(dir, ":");
    char *path = malloc(len + strlen(name) + 3);
    if (!path)
      return NULL;
    snprintf(path, len + strlen(name) + 3, "%.*s/%s",
      len ? (int)len : 1, len ? dir : ".", name);
    if (!access(path, X_OK))
      return path;
    free(path);
    if (!dir[len])
      return NULL;
    dir += len + 1;
  }
}

/* Keep -B overrides first. A private backend moves with the driver, including
 * when a staged installation is relocated from DESTDIR. */
static char *qbe_program(const Config *config) {
  char *path = find_program("qbe", config->prefix);
  if (path)
    return path;
#ifdef QCC_BUNDLED_QBE
  char exe[4096];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe);
  if (n > 0 && (size_t)n < sizeof exe) {
    exe[n] = '\0';
    char *base = strrchr(exe, '/');
    if (base && sizeof exe - (size_t)(base - exe) >= sizeof "/qcc-qbe") {
      strcpy(base, "/qcc-qbe");
      if (access(exe, X_OK) == 0)
        return strdup(exe);
    }
  }
#endif
  return strdup("qbe");
}

/* GCC owns its own option ordering, phase selection, dry run and timing. */
static int host_driver(const Config *config, char **argv) {
  if (config->mode == CONFIG_MODE_DUMP_AST || config->mode == CONFIG_MODE_DUMP_IR) {
    fputs("qcc: error: QCC dumps require the native C99 frontend\n", stderr);
    return 2;
  }
  if (config->program_query && !strcmp(config->program_query, "qbe")) {
    char *path = qbe_program(config);
    if (path && !strcmp(path, "qbe")) {
      free(path);
      path = find_program("qbe", getenv("PATH"));
    }
    puts(path ? path : "qbe");
    free(path);
    return 0;
  }
  argv[0] = "gcc";
  if (config->verbose)
    print_command(argv, 1);
  execvp(argv[0], argv);
  fprintf(stderr, "qcc: error: cannot run gcc: %s\n", strerror(errno));
  return 1;
}

static int emit_and_toolchain(const Config *config, Unit *unit,
  const char *file) {
  char tmpdir[4096] = "";
  char ilpath[4200], asmpath[4200], target_tmp[4200];
  char *stem = NULL, *target = NULL;
  FILE *il = NULL;
  const char *suffix = NULL;
  char *qbe_argv[8];
  char **cc_argv = NULL;
  int status = 1;
  int keep = config->keep_temps;

  stem = stem_name(file);
  suffix = config->mode == CONFIG_MODE_ASSEMBLY ? ".s" : ".o";
  target = output_path_for(config, file, suffix);
  if (!stem || !target) {
    fprintf(stderr, "qcc: error: out of memory\n");
    goto done;
  }
  if (config->dry_run)
    strcpy(tmpdir, "<tmp>");
  else if (make_temp_dir(tmpdir, sizeof tmpdir) != 0)
    goto done;
  snprintf(ilpath, sizeof ilpath, "%s/%s.ssa", tmpdir, stem);
  snprintf(asmpath, sizeof asmpath, "%s/%s.s", tmpdir, stem);

  if (config->dry_run)
    goto commands;
  il = fopen(ilpath, "wb");
  if (!il) {
    fprintf(stderr, "qcc: error: cannot write temporary file: %s\n",
      strerror(errno));
    goto done;
  }
  if (ir_emit_qbe(unit->ir, il) != 0) {
    fprintf(stderr, "qcc: error: cannot emit QBE IL\n");
    fclose(il);
    il = NULL;
    goto done;
  }
  if (fclose(il) != 0) {
    il = NULL;
    fprintf(stderr, "qcc: error: cannot write temporary file: %s\n",
      strerror(errno));
    goto done;
  }
  il = NULL;

commands:
  qbe_argv[0] = qbe_program(config);
  if (!qbe_argv[0])
    goto done;
  qbe_argv[1] = (char *)"-t";
  qbe_argv[2] = (char *)"amd64_sysv";
  qbe_argv[3] = (char *)"-o";
  qbe_argv[4] = asmpath;
  qbe_argv[5] = ilpath;
  qbe_argv[6] = NULL;
  status = run_tool(config, qbe_argv);
  free(qbe_argv[0]);
  if (status != 0 || (config->dry_run && config->mode == CONFIG_MODE_ASSEMBLY))
    goto done;

  if (config->mode == CONFIG_MODE_ASSEMBLY) {
    status = copy_file(asmpath, target);
    goto done;
  }

  snprintf(target_tmp, sizeof target_tmp, "%s.qcc.%ld.tmp", target,
    (long)getpid());
  cc_argv = calloc(config->as_count + 6, sizeof *cc_argv);
  if (!cc_argv) {
    status = 1;
    goto done;
  }
  size_t n = 0;
  cc_argv[n++] = "cc";
  cc_argv[n++] = "-c";
  for (size_t i = 0; i < config->as_count; i++)
    cc_argv[n++] = config->as_args[i];
  cc_argv[n++] = asmpath;
  cc_argv[n++] = "-o";
  cc_argv[n++] = config->dry_run ? target : target_tmp;
  status = run_tool(config, cc_argv);
  if (config->dry_run)
    goto done;
  if (status != 0) {
    unlink(target_tmp);
    goto done;
  }
  status = 1;
  if (rename(target_tmp, target) != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", target,
      strerror(errno));
    unlink(target_tmp);
    goto done;
  }
  status = 0;
done:
  free(cc_argv);
  if (tmpdir[0] && !config->dry_run && keep)
    fprintf(stderr, "qcc: temporary files in %s\n", tmpdir);
  if (tmpdir[0] && !config->dry_run && !keep)
    remove_dir_contents(tmpdir);
  free(stem);
  free(target);
  return status;
}

static int preprocess_file(const Config *config, const char *file) {
  /* -E: scan and preprocess without classifying or parsing. */
  Unit *unit;
  int status = 1;
  FILE *out = stdout;
  char *outpath = NULL, *tmp = NULL;

  unit = unit_create();
  if (unit)
    unit_set_config(unit, config);
  if (!unit || unit_register(unit, file) != 0) {
    fprintf(stderr, "%s: error: cannot open file\n", file);
    unit_destroy(unit);
    return 1;
  }
  if (unit_preprocess(unit) != 0) {
    unit_destroy(unit);
    return 1;
  }
  (void)status;
  if (config->output) {
    outpath = strdup(config->output);
    tmp = outpath ? (char *)malloc(strlen(outpath) + 40) : NULL;
    if (!outpath || !tmp) {
      fprintf(stderr, "qcc: error: out of memory\n");
      goto done;
    }
    snprintf(tmp, strlen(outpath) + 40, "%s.qcc.%ld.tmp", outpath,
      (long)getpid());
    out = fopen(tmp, "wb");
    if (!out) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
        strerror(errno));
      goto done;
    }
  }
  if (unit_dump_pp(unit, out) != 0) {
    fprintf(stderr, "qcc: error: cannot emit preprocessed stream\n");
    if (out != stdout)
      fclose(out);
    goto done;
  }
  if (out != stdout) {
    if (fclose(out) != 0) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
        strerror(errno));
      goto done;
    }
    if (rename(tmp, outpath) != 0) {
      fprintf(stderr, "qcc: error: cannot write '%s': %s\n", outpath,
        strerror(errno));
      goto done;
    }
  }
  status = 0;
done:
  if (status != 0 && tmp)
    unlink(tmp);
  free(tmp);
  free(outpath);
  unit_destroy(unit);
  return status;
}

static int compile_file(const Config *config, const char *file) {
  Unit *unit;
  int status;

  if (config->dry_run) {
    const char *mode = "--dump-ir";
    switch (config->mode) {
    case CONFIG_MODE_DUMP_AST: mode = "--dump-ast"; break;
    case CONFIG_MODE_PREPROCESS: mode = "-E"; break;
    case CONFIG_MODE_SYNTAX: mode = "-fsyntax-only"; break;
    default: break;
    }
    char *frontend[] = {"qcc", (char *)mode, (char *)file, NULL};
    print_command(frontend, 1);
    if (config->mode == CONFIG_MODE_OBJECT || config->mode == CONFIG_MODE_ASSEMBLY)
      return emit_and_toolchain(config, NULL, file);
    return 0;
  }

  unit = unit_create();
  if (unit)
    unit_set_config(unit, config);
  if (!unit || unit_register(unit, file) != 0) {
    fprintf(stderr, "%s: error: cannot open file\n", file);
    unit_destroy(unit);
    return 1;
  }

  if (config->mode == CONFIG_MODE_DUMP_AST || config->mode == CONFIG_MODE_SYNTAX) {
    status = unit_compile(unit);
    if (status == 0 && config->mode == CONFIG_MODE_DUMP_AST)
      ast_dump(unit->tree, 0);
    else if (status < 0)
      status = 1;
    unit_destroy(unit);
    return status;
  }

  if (config->mode == CONFIG_MODE_PREPROCESS) {
    unit_destroy(unit);
    return preprocess_file(config, file);
  }

  status = compile_to_ir(unit);
  if (status != 0) {
    unit_destroy(unit);
    return status;
  }

  if (config->mode == CONFIG_MODE_DUMP_IR) {
    status = dump_ir(config, unit, file);
  } else {
    status = emit_and_toolchain(config, unit, file);
  }
  unit_destroy(unit);
  return status;
}

/* Compile each translation unit independently, then link once in input order. */
static int link_inputs(const Config *config) {
  Config object = *config;
  const char *target = config->output ? config->output : "a.out";
  size_t n = config->input_count;
  char dir[4096];
  char **objects = calloc(n, sizeof *objects);
  char **args = calloc(n + config->ld_count + 6, sizeof *args);
  char *tmp = malloc(strlen(target) + 40);
  int status = 1, highest = 0;

  if (!objects || !args || !tmp) {
    fprintf(stderr, "qcc: error: out of memory\n");
    goto done;
  }
  if (config->dry_run)
    strcpy(dir, "<tmp>");
  else if (make_temp_dir(dir, sizeof dir) != 0)
    goto done;

  object.mode = CONFIG_MODE_OBJECT;
  args[0] = "cc";
  for (size_t i = 0; i < n; i++) {
    const char *input = config->inputs[i];
    const char *ext = strrchr(input, '.');
    if (!config->force_c[i] && ext && (!strcmp(ext, ".o") || !strcmp(ext, ".a"))) {
      objects[i] = config->dry_run ? strdup(input) : realpath(input, NULL);
      if (!objects[i]) {
        fprintf(stderr, "qcc: error: %s: %s\n", input, strerror(errno));
        goto cleanup;
      }
      continue;
    }
    /* Index names keep equal basenames from different directories distinct. */
    char path[4200];
    snprintf(path, sizeof path, "%s/%zu.o", dir, i);
    object.output = path;
    int code = compile_file(&object, input);
    if (code != 0) {
      if (!config->pass_exit_codes) {
        status = code;
        goto cleanup;
      }
      if (code > highest)
        highest = code;
      continue;
    }
    objects[i] = strdup(path);
    if (!objects[i]) {
      fprintf(stderr, "qcc: error: out of memory\n");
      goto cleanup;
    }
  }
  if (highest) {
    status = highest;
    goto cleanup;
  }
  snprintf(tmp, strlen(target) + 40, "%s.qcc.%ld.tmp", target, (long)getpid());
  /* Preserve the position of order-sensitive linker options around archives. */
  size_t pos = 1, flag = 0;
  for (size_t i = 0; i <= n; i++) {
    while (flag < config->ld_count && config->ld_args[flag].before_input == i)
      args[pos++] = config->ld_args[flag++].value;
    if (i < n)
      args[pos++] = objects[i];
  }
  args[pos++] = "-latomic";
  args[pos++] = "-o";
  args[pos] = config->dry_run ? (char *)target : tmp;
  status = run_tool(config, args);
  if (config->dry_run)
    goto cleanup;
  if (status != 0) {
    unlink(tmp);
  } else if (rename(tmp, target) != 0) {
    status = 1;
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", target, strerror(errno));
    unlink(tmp);
  } else {
    status = 0;
  }
cleanup:
  for (size_t i = 0; i < n; i++)
    free(objects[i]);
  if (config->dry_run)
    goto done;
  if (config->keep_temps)
    fprintf(stderr, "qcc: temporary files in %s\n", dir);
  else
    remove_dir_contents(dir);
done:
  free(tmp);
  free(objects);
  free(args);
  return highest > status ? highest : status;
}

static int output_is_input(const Config *config) {
  const char *target = config->output;
  struct stat out, in;

  if (!target && config->mode == CONFIG_MODE_LINK)
    target = "a.out";
  if (!target || stat(target, &out) != 0)
    return 0;
  for (size_t i = 0; i < config->input_count; i++) {
    if (stat(config->inputs[i], &in) == 0 &&
        in.st_dev == out.st_dev && in.st_ino == out.st_ino) {
      fprintf(stderr, "qcc: error: output '%s' is also an input file\n", target);
      return 1;
    }
  }
  return 0;
}

int main(int argc, char** argv) {
  Config* config;
  int status = 0;
  size_t i;

  logger_init();
  logger_register("default", LOG_INFO, stderr);

  config = config_parse(argc, argv);
  if (!config) {
    fputs("qcc: error: out of memory\n", stderr);
    logger_destroy();
    return 1;
  }

  switch (config->status) {
  case CONFIG_DUMP_VERSION:
    puts(QCC_VERSION);
    break;
  case CONFIG_HELP:
    config_help(stdout);
    if (config->verbose) {
      char *help[] = {"gcc", "-v", "--help", NULL};
      fflush(stdout);
      status = tool_run(help);
    }
    break;
  case CONFIG_VERSION:
    fprintf(config->verbose ? stderr : stdout, "qcc %s\n", QCC_VERSION);
    status = 0;
    break;
  case CONFIG_USAGE_ERROR:
    config_usage(stderr);
    status = 2;
    break;
  case CONFIG_UNIMPLEMENTED:
    fprintf(stderr, "qcc: error: option not implemented yet: %s\n",
            config->error_opt);
    status = 2;
    break;
  case CONFIG_OK:
    if (config->host_query || config->host) {
      status = host_driver(config, argv);
      break;
    }
    if (output_is_input(config)) {
      status = 1;
      break;
    }
    if (config->verbose)
      fprintf(stderr, "qcc %s\n", QCC_VERSION);
    if (config->mode == CONFIG_MODE_LINK) {
      status = link_inputs(config);
      break;
    }
    for (i = 0; i < config->input_count; i++) {
      int code = compile_file(config, config->inputs[i]);
      if (code > status)
        status = code;
      if (status != 0 && !config->pass_exit_codes)
        break; /* stop at the first failing input */
    }
    break;
  }

  config_release(config);
  logger_destroy();
  return status;
}
