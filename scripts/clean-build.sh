#!/bin/sh
# Run from the build directory, never recursively across the checkout.
set -eu

rm -rf build dist qcc qcc-qbe libqcc.a config.log config.cache configure~ aclocal.m4~ GNUmakefile.in~ platform.info report.log qcc.pdb
rm -rf autom4te.cache .qbe-build

# Automake recreates dependency files and directory stamps on the next build.
for dir in src tests; do
  if test -L "$dir"; then continue; fi
  rm -rf "$dir/.deps"
  rm -f "$dir/.dirstamp"
  # Older in-tree builds wrote objects alongside their sources.
  for source in "$dir"/*.c; do
    test -f "$source" || continue
    rm -f "${source%.c}.o" "${source%.c}.d"
  done
done
if test ! -L src; then
  rm -f src/qcc-main.o src/x86_backend.o src/x86_regalloc.o
fi

# Leave other build trees (for example build/autotools) and user files alone.
if test ! -L build; then
  rm -f build/.dirstamp
  for probe in pp_dump test_llir test_optimize test_config test_hashmap; do
    rm -f "build/$probe" "build/$probe.d" "build/$probe.o"
  done
  if test ! -L build/plain; then
    rm -f build/plain/*.o build/plain/*.d build/plain/flags build/plain/flags.tmp build/plain/qcc-qbe
    rm -rf build/plain/.qbe-build
  fi
  if test ! -L build/release; then
    rm -f build/release/qcc build/release/qcc-qbe
    rm -rf build/release/obj
  fi
  rmdir build/plain build/release build 2>/dev/null || :
fi
