#!/bin/sh
# Tests of the frame maker and of what it needs in term.c.
# From anywhere: sh keeper/tests/frame.sh [streams] [first seed]
set -e
cd "$(dirname "$0")/../.."
[ -f config.h ] || cp config.def.h config.h
out=keeper/tests/bin
mkdir -p "$out"
cc=${CC:-cc}
flags='-O1 -g -w -I. -DVERSION="0" -DCLUSTERS=1 -D_XOPEN_SOURCE=600 -fsanitize=address,undefined -fno-sanitize-recover=undefined'
# (tnew, called again, leaves the terminal before to nobody)
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS

$cc $flags -o "$out/clusters" keeper/tests/clusters.c -lm -lutil
"$out/clusters"

# the second terminal: every name in it but cl_* is its own
$cc $flags -c -o "$out/client.o" keeper/tests/frame-client.c
objcopy --wildcard --keep-global-symbol='cl_*' "$out/client.o" "$out/client-only.o"
$cc $flags -o "$out/frame-oracle" keeper/tests/frame-oracle.c "$out/client-only.o" -lm -lutil
"$out/frame-oracle" "${1:-1000}" ${2:+"$2"}
