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
version=1.2
digest=a6d50eb952525a234bf76ba151861f73b7a382ac952d985f2b9af1df5368225d
url=https://deb.debian.org/debian/pool/main/q/qbe/qbe_${version}.orig.tar.xz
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
