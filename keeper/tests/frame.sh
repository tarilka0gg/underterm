#!/bin/sh
# Tests of the frame maker. From anywhere: sh keeper/tests/frame.sh [streams]
set -e
cd "$(dirname "$0")/../.."
[ -f config.h ] || cp config.def.h config.h
out=keeper/tests/bin
mkdir -p "$out"
cc=${CC:-cc}
san='-g -fsanitize=address,undefined -fno-sanitize-recover=undefined'

# the second terminal: every name in it but cl_* is its own
$cc -O1 -w -I. '-DVERSION="0"' -D_XOPEN_SOURCE=600 $san -c -o "$out/client.o" keeper/tests/frame-client.c
objcopy --wildcard --keep-global-symbol='cl_*' "$out/client.o" "$out/client-only.o"
$cc -O1 -w -I. '-DVERSION="0"' -D_XOPEN_SOURCE=600 $san -o "$out/frame-oracle" \
	keeper/tests/frame-oracle.c "$out/client-only.o" -lm -lutil
ASAN_OPTIONS=detect_leaks=0 "$out/frame-oracle" "${1:-1000}"
