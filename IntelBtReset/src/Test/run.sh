#!/bin/sh
# Build and run the host test for the pure HCI logic.
# Usage: src/Test/run.sh <path to EDK2 MdePkg>
set -e
cd "$(dirname "$0")"
MDE="${1:?usage: src/Test/run.sh <path to EDK2 MdePkg>}"
clang -std=c11 -Wall -Wextra -Werror -Wno-macro-redefined -fshort-wchar -fsanitize=address,undefined \
  -I"$MDE/Include" -I"$MDE/Include/X64" \
  TestHci.c ../IntelBtHci.c -o "${TMPDIR:-/tmp}/IbtTestHci"
"${TMPDIR:-/tmp}/IbtTestHci"
