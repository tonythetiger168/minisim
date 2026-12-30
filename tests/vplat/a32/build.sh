#!/bin/sh
# build.sh - rebuild the bare-metal a7 test programs in elf/ (checked in, so
# the tests need no cross compiler). Needs clang and ld.lld.
set -e
cd "$(dirname "$0")"
mkdir -p elf
for p in ${*:-a7sys a7t}; do
    clang --target=armv7a-none-eabi -c -o /tmp/$p.$$.o $p.S
    ld.lld -T link.ld -o elf/$p.elf /tmp/$p.$$.o
    rm -f /tmp/$p.$$.o
done
