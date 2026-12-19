#!/usr/bin/env bash
# Build gen_wacup_winefixes.dll (32-bit, like WACUP) with the mingw cross compiler.
set -e
cd "$(dirname "$0")"
i686-w64-mingw32-windres wacup_winefixes.rc -O coff -o rc.o
i686-w64-mingw32-gcc -O2 -shared -o gen_wacup_winefixes.dll gen_wacup_winefixes.c rc.o -luser32 -lgdi32
rm -f rc.o
