#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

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

static int emit_and_toolchain(const Config *config, Unit *unit,
  const char *file) {
  char tmpdir[4096] = "";
  char ilpath[4200], asmpath[4200], target_tmp[4200];
  char *stem = NULL, *target = NULL;
  FILE *il = NULL;
  const char *suffix = NULL;
  char *qbe_argv[8];
  char *cc_argv[8];
  int status = 1;
  int keep = config->keep_temps;

  stem = stem_name(file);
  if (config->mode == CONFIG_MODE_ASSEMBLY)
    suffix = ".s";
  else if (config->mode == CONFIG_MODE_OBJECT)
    suffix = ".o";
  target = output_path_for(config, file, suffix ? suffix : ".out");
  if (!stem || !target) {
    fprintf(stderr, "qcc: error: out of memory\n");
    goto done;
  }
  if (make_temp_dir(tmpdir, sizeof tmpdir) != 0)
    goto done;
  snprintf(ilpath, sizeof ilpath, "%s/%s.ssa", tmpdir, stem);
  snprintf(asmpath, sizeof asmpath, "%s/%s.s", tmpdir, stem);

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

  qbe_argv[0] = (char *)"qbe";
  qbe_argv[1] = (char *)"-t";
  qbe_argv[2] = (char *)"amd64_sysv";
  qbe_argv[3] = (char *)"-o";
  qbe_argv[4] = asmpath;
  qbe_argv[5] = ilpath;
  qbe_argv[6] = NULL;
  if (tool_run(qbe_argv) != 0)
    goto done;

  if (config->mode == CONFIG_MODE_ASSEMBLY) {
    status = copy_file(asmpath, target);
    goto done;
  }

  snprintf(target_tmp, sizeof target_tmp, "%s.qcc.%ld.tmp", target,
    (long)getpid());
  cc_argv[0] = (char *)"cc";
  if (config->mode == CONFIG_MODE_OBJECT) {
    cc_argv[1] = (char *)"-c";
    cc_argv[2] = asmpath;
    cc_argv[3] = (char *)"-o";
    cc_argv[4] = target_tmp;
    cc_argv[5] = NULL;
  } else {
    cc_argv[1] = asmpath;
    cc_argv[2] = (char *)"-o";
    cc_argv[3] = target_tmp;
    cc_argv[4] = NULL;
  }
  if (tool_run(cc_argv) != 0) {
    unlink(target_tmp);
    goto done;
  }
  if (rename(target_tmp, target) != 0) {
    fprintf(stderr, "qcc: error: cannot write '%s': %s\n", target,
      strerror(errno));
    unlink(target_tmp);
    goto done;
  }
  status = 0;
done:
  if (tmpdir[0] && !keep)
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

  unit = unit_create();
  if (unit)
    unit_set_config(unit, config);
  if (!unit || unit_register(unit, file) != 0) {
    fprintf(stderr, "%s: error: cannot open file\n", file);
    unit_destroy(unit);
    return 1;
  }

  /* The no-mode invocation keeps the historical AST dump. */
  if (config->mode == CONFIG_MODE_COMPILE && !config->output) {
    status = unit_compile(unit);
    if (status == 0)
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
  case CONFIG_HELP:
    config_usage(stdout);
    status = 0;
    break;
  case CONFIG_VERSION:
    printf("qcc %s\n", QCC_VERSION);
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
    for (i = 0; i < config->input_count; i++) {
      status = compile_file(config, config->inputs[i]);
      if (status != 0)
        break; /* stop at the first failing input */
    }
    break;
  }

  config_release(config);
  logger_destroy();
  return status;
}
