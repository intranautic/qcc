#!/bin/sh
set -eu

prefix=${PREFIX:-/usr/local}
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
if [ "$uninstall" -eq 1 ]; then
  exec make -C "$repo" uninstall PREFIX="$prefix" DESTDIR="$destdir"
fi
exec make -C "$repo" install PREFIX="$prefix" DESTDIR="$destdir"
