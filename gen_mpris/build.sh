#!/usr/bin/env bash
# Build gen_mpris.dll (32-bit, like WACUP) with the mingw cross compiler.
set -e
cd "$(dirname "$0")"
i686-w64-mingw32-gcc -O2 -Wall -Wno-misleading-indentation -shared -static-libgcc -o gen_mpris.dll gen_mpris.c -lws2_32 -lole32 -lruntimeobject -luser32 -lgdi32 -ladvapi32
