#!/usr/bin/env bash
# Build both plugins for 32- and 64-bit, then zip them into dist/ (wacup-wine-plugins-<version>-win32.zip / -win64.zip).
# Usage: build-all.sh [version]
set -e
cd "$(dirname "$0")"
ver="${1:-dev}"
rm -rf dist
for bits in 32 64; do
  ./gen_wacup_winefixes/build.sh $bits
  ./gen_mpris/build.sh $bits
  cp LICENSE README.md "dist/$bits/"
  (cd "dist/$bits" && zip -q -r "../wacup-wine-plugins-$ver-win$bits.zip" .)
done
ls -l dist/*.zip
