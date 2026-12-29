#!/bin/sh
# Assembles stubs/guestlibs.s with the host clang (the assembler needs no linker or sysroot) and writes src/stub_blob.inc.
# The .inc is committed, so a normal build does not need this.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d)
clang --target=armv7a-linux-gnueabihf -march=armv8-a -c stubs/guestlibs.s -o "$t/s.o"
python3 -I scripts/blob2inc.py "$t/s.o" > src/stub_blob.inc
rm -rf "$t"
echo "wrote src/stub_blob.inc"
