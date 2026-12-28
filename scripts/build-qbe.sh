#!/bin/sh
# Called in the build directory. Never execute a downloaded Makefile before
# checking the upstream source archive against its pinned SHA-256.
set -eu
# GNU Make executes recursive recipes even under -n, -q and -t.
flags=${MAKEFLAGS-}
case ${flags%% *} in
  *[nqt]*) exit 0 ;;
esac
fetch=$1 hash=$2 make=$3 cc=$4
if test "$#" -eq 5; then
  mkdir -p "$5"
  cd "$5"
fi
version=1.3
digest=d587905d620dc5e1d2bfa7c2cc642b9b837aa89a3188c6e37b53d756cf66e320
url=https://c9x.me/compile/release/qbe-${version}.tar.xz
mkdir -p .qbe-build
cd .qbe-build
archive=qbe-$version.tar.xz

verify() {
  case "$hash" in
    sha256sum) sha256sum -c - ;;
    shasum) shasum -a 256 -c - ;;
    *) exit 1 ;;
  esac
}

if test ! -f "$archive"; then
  trap 'rm -f "$archive.part"' EXIT
  case "$fetch" in
    curl) curl -fsSL --proto '=https' --retry 2 -o "$archive.part" "$url" ;;
    wget) wget --https-only -O "$archive.part" "$url" ;;
    *) exit 1 ;;
  esac
  echo "$digest  $archive.part" | verify
  mv "$archive.part" "$archive"
else
  echo "$digest  $archive" | verify
fi
tar -xJf "$archive"
"$make" -C "qbe-$version" CC="$cc" qbe
cp "qbe-$version/qbe" ../qcc-qbe
