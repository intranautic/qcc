# Standalone GNU Make build. After ./configure, GNUmakefile takes precedence.
ifeq ($(OS),Windows_NT)
include Makefile.windows
else

CC              ?= cc
CFLAGS          ?= -O2
RELEASE_CFLAGS  ?= -O2 -DNDEBUG
PYTHON3         ?= python3
INSTALL         ?= install
ifeq ($(shell id -u 2>/dev/null),0)
prefix          ?= /usr/local
else
prefix          ?= $(if $(HOME),$(HOME)/.local,/usr/local)
endif
PREFIX          ?= $(prefix)
BINDIR          ?= $(PREFIX)/bin
QBE             ?= auto
FETCH           ?= $(shell command -v curl >/dev/null && echo curl || echo wget)
HASH            ?= $(shell command -v sha256sum >/dev/null && echo sha256sum || echo shasum)

SOURCES := $(wildcard src/*.c)
HEADERS := $(wildcard include/qcc/*.h)
OBJDIR := build/plain
RELEASE := build/release
OBJECTS := $(patsubst src/%.c,$(OBJDIR)/%.o,$(SOURCES))
RELEASE_OBJECTS := $(patsubst src/%.c,$(RELEASE)/obj/%.o,$(SOURCES))
UNIT_PROBES := build/test_config build/test_codegen build/test_error \
	build/test_hashmap build/test_ir_emit build/test_ir_pool build/test_llir \
	build/test_optimize build/test_opt_cse build/test_opt_licm build/test_opt_strength \
	build/test_opt_inline build/test_ast build/test_lexer build/test_literal build/test_logger build/test_parser \
	build/test_semantics build/test_source build/test_symbol build/test_token
PROBES := build/pp_dump $(UNIT_PROBES)
COMMON := -D_DEFAULT_SOURCE -Iinclude -std=c99 -MMD -MP
TEST_LDLIBS ?= -latomic -pthread
SYSTEM_QBE := $(shell command -v qbe 2>/dev/null)
# QBE binaries do not print a version number, so probe -h output for the
# amd64_win target that appeared in QBE 1.3 (Windows ABI): a system QBE is
# new enough only if it lists that target. In auto mode an outdated or
# missing system QBE falls back to the bundled backend (including for
# `make install`).
QBE_MIN_VERSION := 1.3
SYSTEM_QBE_OK := $(if $(SYSTEM_QBE),$(shell $(SYSTEM_QBE) -h </dev/null 2>&1 | grep -q 'amd64_win' && echo yes))
BACKEND := $(QBE)
ifeq ($(QBE),auto)
BACKEND := $(if $(SYSTEM_QBE_OK),system,bundled)
endif
QBE_TEST := qbe
ifeq ($(BACKEND),bundled)
QBE_TEST := $(CURDIR)/qcc-qbe
endif

.PHONY: all release debug check check-all unit tests e2e ir-check multi-check \
	negative selfhost sanitize-check fuzz install uninstall \
	clean distclean format
all: qcc
release: $(RELEASE)/qcc
debug: DEBUG = -DQCC_DEBUG
debug: qcc

ifeq ($(BACKEND),bundled)
QCC_BUNDLED := yes
qcc: qcc-qbe
$(RELEASE)/qcc: $(RELEASE)/qcc-qbe

# Share the verified archive and backend between development and release.
$(OBJDIR)/qcc-qbe: scripts/build-qbe.sh
	$(SHELL) "$<" "$(FETCH)" "$(HASH)" "$(MAKE)" "$(CC)" "$(@D)"

qcc-qbe $(RELEASE)/qcc-qbe: $(OBJDIR)/qcc-qbe
	@mkdir -p "$(@D)"
	$(INSTALL) -m 755 "$<" "$@"
else ifeq ($(BACKEND),system)
ifeq ($(SYSTEM_QBE),)
.PHONY: missing-qbe
qcc $(RELEASE)/qcc: | missing-qbe
missing-qbe:
	@echo 'QBE=system requires qbe on PATH' >&2; exit 1
else ifneq ($(SYSTEM_QBE_OK),yes)
$(warning QBE=system: $(SYSTEM_QBE) has no amd64_win target (QBE < $(QBE_MIN_VERSION)); using it anyway per QBE=system. Use QBE=auto or QBE=bundled to bundle QBE $(QBE_MIN_VERSION))
endif
else
$(error QBE must be auto, system or bundled)
endif

# Only recompile when the effective flags change, including DEBUG and QBE.
.PHONY: FORCE
FORCE:
$(OBJDIR)/flags: private FLAGS = $(CFLAGS) $(DEBUG)
$(RELEASE)/obj/flags: private FLAGS = $(RELEASE_CFLAGS)
# Preserve single quotes in command-line macro definitions.
flag_string = $(CC) $(COMMON) $(CPPFLAGS) $(FLAGS) $(LDFLAGS) $(LDLIBS)
$(OBJDIR)/flags $(RELEASE)/obj/flags: FORCE
	@mkdir -p "$(@D)"
	@printf '%s\n' '$(subst ','"'"',$(flag_string))' > "$@.tmp"
	@cmp -s "$@.tmp" "$@" && rm -f "$@.tmp" || mv "$@.tmp" "$@"

$(OBJDIR)/%.o: src/%.c $(OBJDIR)/flags
	$(CC) $(COMMON) $(CPPFLAGS) $(CFLAGS) $(DEBUG) -c "$<" -o "$@"

$(RELEASE)/obj/%.o: src/%.c $(RELEASE)/obj/flags
	$(CC) $(COMMON) $(CPPFLAGS) $(RELEASE_CFLAGS) -c "$<" -o "$@"

qcc: $(OBJECTS)
	$(CC) $(CFLAGS) $(LDFLAGS) $(OBJECTS) $(LDLIBS) -o "$@"

$(RELEASE)/qcc: $(RELEASE_OBJECTS)
	$(CC) $(RELEASE_CFLAGS) $(LDFLAGS) $(RELEASE_OBJECTS) $(LDLIBS) -o "$@"

install: release
	$(INSTALL) -d -m 755 "$(DESTDIR)$(BINDIR)"
ifeq ($(BACKEND),bundled)
	$(INSTALL) -m 755 $(RELEASE)/qcc-qbe "$(DESTDIR)$(BINDIR)/qcc-qbe"
endif
	$(INSTALL) -m 755 $(RELEASE)/qcc "$(DESTDIR)$(BINDIR)/qcc"

uninstall:
	$(RM) "$(DESTDIR)$(BINDIR)/qcc" "$(DESTDIR)$(BINDIR)/qcc-qbe"

$(PROBES): build/%: tests/%.c $(filter-out $(OBJDIR)/main.o,$(OBJECTS))
	$(CC) $(COMMON) $(CPPFLAGS) $(CFLAGS) $(DEBUG) $(LDFLAGS) $< \
	  $(filter %.o,$^) $(LDLIBS) $(TEST_LDLIBS) -o "$@"

-include $(OBJECTS:.o=.d) $(RELEASE_OBJECTS:.o=.d) $(addsuffix .d,$(PROBES))

check: tests e2e
check-all: check selfhost sanitize-check
unit: qcc $(PROBES)
	@set -e; for t in $(UNIT_PROBES); do \
	  printf 'unit %s\n' "$$t"; QCC_QBE="$(QBE_TEST)" "$$t" >/dev/null; \
	done
tests: unit
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_tests.py
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_negative.py
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_ir.py
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_multi.py

e2e: qcc
	QCC_BUNDLED="$(QCC_BUNDLED)" QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_e2e.py

ir-check: qcc
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_ir.py

multi-check: qcc
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_multi.py

negative: qcc
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_negative.py

selfhost: qcc
	QCC_BUNDLED="$(QCC_BUNDLED)" QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_selfhost.py

sanitize-check:
	QCC_BUILD_DIR="$(CURDIR)" QCC_BUNDLED="$(QCC_BUNDLED)" \
	$(PYTHON3) tools/run_sanitize.py

fuzz: qcc
	FUZZ_SEED="$(FUZZ_SEED)" FUZZ_ITERATIONS="$(FUZZ_ITERATIONS)" \
	FUZZ_TIMEOUT="$(FUZZ_TIMEOUT)" FUZZ_JOBS="$(FUZZ_JOBS)" \
  FUZZ_KEEP=$(FUZZ_KEEP) \
	$(PYTHON3) tools/run_fuzz.py ./qcc

clean:
	$(SHELL) scripts/clean-build.sh

distclean: clean
	$(RM) config.status config.cache GNUmakefile

format:
	clang-format -i $(SOURCES) $(HEADERS)

endif
