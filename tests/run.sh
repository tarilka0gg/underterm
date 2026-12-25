#!/bin/sh
# Model tests of the terminal core (term.c without a window) and checks of the
# Wayland picture routines against reference results. Run from the top
# folder: make check
set -e
cd "$(dirname "$0")/.."
[ -f config.h ] || cp config.def.h config.h
out=tests/bin
mkdir -p "$out"
cc=${CC:-cc}
flags='-O1 -w -I. -Itests -DVERSION=\"0\" -D_XOPEN_SOURCE=600'

build() { # name, extra flags and libraries
	name=$1; shift
	eval "$cc $flags -o $out/$name tests/$name.c $* -lm -lutil -lz"
}

build model-stream
build model-history
build model-draw
build model-emoji
build model-parse
build pump-check -pthread
build settle
sed -n '/^\/\* types used in config.h/,/^#include "config.h"/p' x.c | grep -v '^#include\|^static.*(const Arg \*);\|^void search' >"$out/settings-types.h"
{ sed -n '/^static int boldbright/,/^static int wheellines/p' x.c; sed -n '/^match(/,/^}/p' x.c | sed '1i static int'; } >"$out/settings-vars.h"
build settings "-g -fsanitize=address,undefined -fno-sanitize-recover=undefined" \
	"-DHISTSIZE=$(sed -n 's/^HISTSIZE = //p' config.mk)" "$(pkg-config --cflags --libs fontconfig)"
build model-find "-g -fsanitize=address,undefined"
pix="$(pkg-config --cflags --libs pixman-1)"
sed -n '/^\/\* b over a by f of 256/,/^ \* The pixmap (pw x ph/p' wl-port/grwl.h | head -n -2 >"$out/scaler.h"
build scaler-check "$pix"
build over-row-check
sed -n '/^wblend(/,/^#endif/{p}' wl-port/shim.c | sed '1i static inline uint32_t' >"$out/mask-row.h"
sed -n '/^grwl_lerp(/,/^ \* For `count` pixels/p' wl-port/grwl.h | sed '1i static inline uint32_t' | head -n -2 >>"$out/mask-row.h"
build mask-row-check
build model-graphics "-D_GNU_SOURCE -g -fsanitize=address,undefined -fno-sanitize-recover=undefined" \
	"$(pkg-config --cflags --libs pixman-1 libpng zlib)"

# random escape-sequence streams: the screen must end the same as it always has
"$out/model-stream" 5000 >"$out/streams"
[ "$(wc -l <"$out/streams")" = 5000 ] || { echo "model-stream: ended early" >&2; exit 1; }
sum=$(md5sum <"$out/streams" | cut -d' ' -f1)
want=$(cat tests/model-stream.md5)
[ "$sum" = "$want" ] || { echo "model-stream: $sum, expected $want" >&2; exit 1; }
echo "model-stream: 5000 streams as recorded"
"$out/model-history" 600
"$out/model-draw" 1000
"$out/model-emoji"
"$out/model-parse"
"$out/pump-check"
"$out/settle"
"$out/model-find"
"$out/settings"
"$out/scaler-check"
"$out/over-row-check"
"$out/mask-row-check"
ASAN_OPTIONS=hard_rss_limit_mb=2000 "$out/model-graphics"
echo "all checks passed"
