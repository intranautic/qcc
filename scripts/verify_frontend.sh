#!/bin/sh
# Full frontend acceptance sequence for qcc (run from the repo root).
#
# Covers: full rebuild, all five focused Frontend selections, the whole
# suite, the smoke fixture, and the hashmap integration gate. The gcc
# acceptance comparison over the checked fixtures is a pass-gate item and
# stays with the orchestrator; the fixtures live in tools/run_tests.py.
#
# Usage: ./scripts/verify_frontend.sh

set -e

make -B
python3 tools/run_tests.py Frontend.test_checked Frontend.test_file \
        Frontend.test_lex Frontend.test_macro Frontend.test_smoke
make tests
./qcc test.c
mkdir -p build
gcc -D_DEFAULT_SOURCE -std=c99 -Iinclude tests/test_hashmap.c \
        src/hashmap.c src/list.c -o build/test_hashmap
./build/test_hashmap
echo "verify_frontend: all checks passed"
