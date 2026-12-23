# Standalone GNU Make build. After ./configure, GNUmakefile takes precedence.
CC              ?= cc
CFLAGS          ?= -O2
RELEASE_CFLAGS  ?= -O2 -DNDEBUG
PYTHON3         ?= python3
INSTALL         ?= install
prefix          ?= /usr/local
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
	build/test_hashmap build/test_ir_emit build/test_llir \
	build/test_optimize build/test_ast build/test_lexer build/test_literal build/test_logger build/test_parser \
	build/test_semantics build/test_source build/test_symbol build/test_token
PROBES := build/pp_dump $(UNIT_PROBES)
COMMON := -D_DEFAULT_SOURCE -Iinclude -std=c99 -MMD -MP
TEST_LDLIBS ?= -latomic -pthread
SYSTEM_QBE := $(shell command -v qbe 2>/dev/null)
BACKEND := $(QBE)
ifeq ($(QBE),auto)
BACKEND := $(if $(SYSTEM_QBE),system,bundled)
endif
QBE_TEST := qbe
ifeq ($(BACKEND),bundled)
QBE_TEST := $(CURDIR)/qcc-qbe
endif

.PHONY: all release debug check check-all unit tests e2e ir-check multi-check \
	negative selfhost sanitize-check fuzz fuzz-sanitize install uninstall \
	clean distclean format
all: qcc
release: $(RELEASE)/qcc
debug: DEBUG = -DQCC_DEBUG
debug: qcc

ifeq ($(BACKEND),bundled)
QBE_FLAGS := -DQCC_BUNDLED_QBE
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
flag_string = $(CC) $(COMMON) $(CPPFLAGS) $(FLAGS) $(QBE_FLAGS) $(LDFLAGS) $(LDLIBS)
$(OBJDIR)/flags $(RELEASE)/obj/flags: FORCE
	@mkdir -p "$(@D)"
	@printf '%s\n' '$(subst ','"'"',$(flag_string))' > "$@.tmp"
	@cmp -s "$@.tmp" "$@" && rm -f "$@.tmp" || mv "$@.tmp" "$@"

$(OBJDIR)/%.o: src/%.c $(OBJDIR)/flags
	$(CC) $(COMMON) $(CPPFLAGS) $(QBE_FLAGS) $(CFLAGS) $(DEBUG) -c "$<" -o "$@"

$(RELEASE)/obj/%.o: src/%.c $(RELEASE)/obj/flags
	$(CC) $(COMMON) $(CPPFLAGS) $(QBE_FLAGS) $(RELEASE_CFLAGS) -c "$<" -o "$@"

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
	QCC_BUILD_DIR="$(CURDIR)" FUZZ_SEED="$(FUZZ_SEED)" \
	FUZZ_ITERATIONS="$(FUZZ_ITERATIONS)" FUZZ_TIMEOUT="$(FUZZ_TIMEOUT)" \
	FUZZ_CATEGORY="$(FUZZ_CATEGORY)" \
	$(PYTHON3) tools/run_fuzz.py

fuzz-sanitize: qcc
	QCC_BUNDLED="$(QCC_BUNDLED)" QCC_BUILD_DIR="$(CURDIR)" \
	FUZZ_SEED="$(FUZZ_SEED)" \
	FUZZ_ITERATIONS="$(FUZZ_ITERATIONS)" FUZZ_TIMEOUT="$(FUZZ_TIMEOUT)" \
	FUZZ_CATEGORY="$(FUZZ_CATEGORY)" \
	$(PYTHON3) tools/run_fuzz_sanitize.py

clean:
	$(SHELL) scripts/clean-build.sh

distclean: clean
	$(RM) config.status config.cache GNUmakefile

format:
	clang-format -i $(SOURCES) $(HEADERS)
