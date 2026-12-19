#!/usr/bin/env bash
# Build gen_mpris.dll with the mingw-w64 cross compiler.
# Usage: build.sh [32|64]   (default 32; WACUP itself is 32-bit)   Output: ../dist/<bits>/
set -e
cd "$(dirname "$0")"
case "${1:-32}" in
  32) CC=i686-w64-mingw32-gcc ;;
  64) CC=x86_64-w64-mingw32-gcc ;;
  *) echo "usage: $0 [32|64]" >&2; exit 2 ;;
esac
out="../dist/${1:-32}"; mkdir -p "$out"
$CC -O2 -Wall -Wno-misleading-indentation -shared -static-libgcc -o "$out/gen_mpris.dll" gen_mpris.c -lws2_32 -lole32 -lruntimeobject -luser32 -lgdi32 -ladvapi32
cp gen_mpris_bridge.py "$out/"
