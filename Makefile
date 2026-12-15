CC         ?= gcc
MAIN       = qcc

SRC_DIR    = src
HEADER_DIR = include

HEADERS    = $(wildcard include/$(MAIN)/*.h)
CFLAGS     = -D_DEFAULT_SOURCE $(DEBUG) -std=c99 -I include -g
RELEASE_CFLAGS ?= -D_DEFAULT_SOURCE -std=c99 -I include -O2 -DNDEBUG

SRCS       = $(wildcard src/*.c)
OBJS       = $(SRCS:%.c=%.o)

# every project object except the driver entry point
LIB_OBJS   = $(filter-out $(SRC_DIR)/main.o,$(OBJS))

PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
DESTDIR    ?=
INSTALL    ?= install

BUILD_DIR  = build
RELEASE_DIR = $(BUILD_DIR)/release
RELEASE_OBJ_DIR = $(RELEASE_DIR)/obj
RELEASE_BIN = $(RELEASE_DIR)/$(MAIN)
RELEASE_OBJS = $(patsubst $(SRC_DIR)/%.c,$(RELEASE_OBJ_DIR)/%.o,$(SRCS))
PP_DUMP    = $(BUILD_DIR)/pp_dump
PP_DUMP_OBJ = $(BUILD_DIR)/pp_dump.o

TESTS_DIR  = tests
TESTS_SRCS = $(wildcard tests/*.c)
TESTS_BINS = $(patsubst %.c,%,$(TESTS_SRCS))

all: $(MAIN)

$(MAIN): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $(MAIN)

$(RELEASE_OBJ_DIR):
	mkdir -p "$@"

$(RELEASE_OBJ_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS) | $(RELEASE_OBJ_DIR)
	$(CC) $(RELEASE_CFLAGS) -c "$<" -o "$@"

$(RELEASE_BIN): $(RELEASE_OBJS)
	$(CC) $(RELEASE_CFLAGS) $(RELEASE_OBJS) -o "$@"

release: $(RELEASE_BIN)

install: release
	$(INSTALL) -d -m 755 "$(DESTDIR)$(BINDIR)"
	$(INSTALL) -m 755 "$(RELEASE_BIN)" "$(DESTDIR)$(BINDIR)/$(MAIN)"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/$(MAIN)"

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(PP_DUMP_OBJ): $(TESTS_DIR)/pp_dump.c $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(PP_DUMP): $(PP_DUMP_OBJ) $(LIB_OBJS)
	$(CC) $(CFLAGS) $^ -o $@

clean:
	rm -rf $(MAIN) $(RELEASE_DIR) $(OBJS)
	find . -name "*~" -exec rm {} \;
	find . -name "*.o" -exec rm {} \;

debug: clean
	$(MAKE) all DEBUG=-DQCC_DEBUG

$(BUILD_DIR)/test_llir: tests/test_llir.c src/llir.c include/qcc/llir.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_llir.c src/llir.c -o $@

$(BUILD_DIR)/test_optimize: tests/test_optimize.c src/llir.c src/cfg.c src/ssa.c src/optimize.c $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_optimize.c src/llir.c src/cfg.c src/ssa.c src/optimize.c -o $@

tests: $(MAIN) $(PP_DUMP) $(BUILD_DIR)/test_llir $(BUILD_DIR)/test_optimize
	python3 tools/run_tests.py

e2e: $(MAIN)
	python3 tools/run_e2e.py

format:
	clang-format -i $(SRCS) $(HEADERS)

.PHONY: all clean debug release install uninstall tests e2e format
