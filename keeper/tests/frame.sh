#!/bin/sh
# Tests of the frame maker and of what it needs in term.c.
# From anywhere: sh keeper/tests/frame.sh [streams] [first seed]
# With XTERM=folder of npm packages (@xterm/headless, addon-unicode11, unpacked
# as frame-xterm.mjs has them) also with xterm.js as the terminal, for a tenth
# of the streams. With RECORDINGS=bench/recordings the output of real programs
# is taken too.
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

# two rounds of each, one with rows pushed, and some more with damaged bytes
if [ -n "$RECORDINGS" ]; then
	"$out/frame-oracle" $(( 2 * $(ls "$RECORDINGS"/*.rec | wc -l) + 1 )) "${2:-1}" test "$RECORDINGS"/*.rec
	"$out/frame-oracle" $(( ${1:-1000} / 10 + 1 )) "${2:-1}" hostile "$RECORDINGS"/*.rec
fi

[ -n "$XTERM" ] || exit 0
some=$(( (${1:-1000} + 9) / 10 ))
for table in own 6 11; do
	"$out/frame-oracle" "$some" "${2:-1}" dump | node keeper/tests/frame-xterm.mjs "$XTERM" $table
	[ -z "$RECORDINGS" ] || "$out/frame-oracle" $(( 2 * $(ls "$RECORDINGS"/*.rec | wc -l) + 1 )) "${2:-1}" dump \
		"$RECORDINGS"/*.rec | node keeper/tests/frame-xterm.mjs "$XTERM" $table
done
