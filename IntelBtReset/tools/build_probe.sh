#!/bin/sh
# Build the macOS probe. Usage: tools/build_probe.sh [path to MdePkg]
set -e
cd "$(dirname "$0")"
MDE="${1:?usage: tools/build_probe.sh <path to EDK2 MdePkg>}"
clang -Wall -Wno-macro-redefined -fshort-wchar -I"$MDE/Include" -I"$MDE/Include/X64" \
  ibtprobe.c ../src/IntelBtHci.c -framework IOKit -framework CoreFoundation -o ibtprobe
