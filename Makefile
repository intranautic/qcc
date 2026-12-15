# Standalone GNU Make build. After ./configure, GNUmakefile takes precedence.
CC              ?= cc
CFLAGS          ?= -g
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
PROBES := build/pp_dump build/test_llir build/test_optimize build/test_config
COMMON := -D_DEFAULT_SOURCE -Iinclude -std=c99 -MMD -MP
SYSTEM_QBE := $(shell command -v qbe 2>/dev/null)
BACKEND := $(QBE)
ifeq ($(QBE),auto)
BACKEND := $(if $(SYSTEM_QBE),system,bundled)
endif

.PHONY: all release debug check tests e2e install uninstall clean distclean format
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
	  $(filter %.o,$^) $(LDLIBS) -o "$@"

-include $(OBJECTS:.o=.d) $(RELEASE_OBJECTS:.o=.d) $(addsuffix .d,$(PROBES))

check: tests e2e
tests: qcc $(PROBES)
	./build/test_config
	QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_tests.py

e2e: qcc
	QCC_BUNDLED="$(QCC_BUNDLED)" QCC_BUILD_DIR="$(CURDIR)" $(PYTHON3) tools/run_e2e.py

clean:
	$(RM) qcc qcc-qbe $(PROBES) $(addsuffix .d,$(PROBES))
	$(RM) $(OBJDIR)/*.o $(OBJDIR)/*.d $(OBJDIR)/flags $(OBJDIR)/qcc-qbe
	$(RM) $(RELEASE)/qcc $(RELEASE)/qcc-qbe
	$(RM) -r $(RELEASE)/obj

distclean: clean
	$(RM) -r $(OBJDIR)/.qbe-build

format:
	clang-format -i $(SOURCES) $(HEADERS)
