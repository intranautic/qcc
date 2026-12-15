#!/bin/sh
set -eu

prefix=${PREFIX:-}
destdir=${DESTDIR:-}
uninstall=0

while [ "$#" -gt 0 ]; do
  case "$1" in
    --uninstall)
      uninstall=1
      ;;
    --prefix=*)
      prefix=${1#*=}
      ;;
    --prefix)
      shift
      if [ "$#" -eq 0 ]; then
        echo "install.sh: --prefix requires a directory" >&2
        exit 2
      fi
      prefix=$1
      ;;
    -h|--help)
      echo "usage: install.sh [--prefix DIR] [--uninstall]"
      exit 0
      ;;
    *)
      echo "usage: install.sh [--prefix DIR] [--uninstall]" >&2
      exit 2
      ;;
  esac
  shift
done

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
target=install
if [ "$uninstall" -eq 1 ]; then
  target=uninstall
fi
set -- -C "$repo" "$target" DESTDIR="$destdir"
if [ -n "$prefix" ]; then
  set -- "$@" prefix="$prefix" PREFIX="$prefix"
fi
exec make "$@"
