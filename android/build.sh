#!/bin/sh
# Builds the Android libraries for each ABI into android/out/<abi>:
#   libutdeps.so  FreeType, HarfBuzz, fontconfig, expat, pixman, libpng
#   libutcore.so  underterm (term.c, graphics.c, and x.c as gen/android.c)
#   libuthost.so  the JNI side (host.c), what the app loads
# The libraries of the first must be built first: android/deps.sh.
#   ANDROID_NDK=/path/to/ndk sh android/build.sh [abi...]
set -eu
: "${ANDROID_NDK:?set ANDROID_NDK}"
: "${UT_ANDROID:=$HOME/.cache/underterm-android}"
API=26
here=$(cd "$(dirname "$0")" && pwd)
top=$here/..
TC=$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64
VERSION=$(sed -n 's/^VERSION = //p' "$top/config.mk")
HISTSIZE=$(sed -n 's/^HISTSIZE = //p' "$top/config.mk")

python3 "$here/mkandroid.py"

[ $# -gt 0 ] || set -- arm64-v8a x86_64
for abi; do
	case $abi in
	arm64-v8a) triple=aarch64-linux-android ;;
	x86_64) triple=x86_64-linux-android ;;
	*) echo "unknown abi $abi"; exit 1 ;;
	esac
	CC=$TC/bin/$triple$API-clang
	P=$UT_ANDROID/$abi/prefix
	O=$here/out/$abi
	B=$here/obj/$abi
	mkdir -p "$O" "$B"

	# Android's own FreeType, libpng, expat and HarfBuzz are in the app's process: a name the core asks for
	# could be found in them first. Every name these libraries define gets "ut_" before it, in them and in
	# what calls them, so the core can only reach its own.
	libs="libfontconfig libexpat libharfbuzz libfreetype libpixman-1 libpng16"
	for l in $libs; do $TC/bin/llvm-nm -g --defined-only "$P/lib/$l.a"; done 2>/dev/null |
		awk 'NF == 3 { print $3 " ut_" $3 }' | sort -u > "$B/rename"
	for l in $libs; do $TC/bin/llvm-objcopy --redefine-syms="$B/rename" "$P/lib/$l.a" "$B/$l.a"; done

	# the libraries, as one shared library (so the terminals share them)
	$CC -shared -o "$O/libutdeps.so" -Wl,-soname,libutdeps.so \
		-Wl,--whole-archive "$B/libfontconfig.a" "$B/libexpat.a" \
		"$B/libharfbuzz.a" "$B/libfreetype.a" "$B/libpixman-1.a" \
		"$B/libpng16.a" -Wl,--no-whole-archive \
		-static-libstdc++ -lz -lm -Wl,-z,max-page-size=16384 -Wl,--gc-sections

	CF="-O2 -fPIC -DWAYLAND -D_GNU_SOURCE -DVERSION=\"$VERSION\" -D_XOPEN_SOURCE=600 -DHISTSIZE=$HISTSIZE
		-I$here/gen -I$here -I$top -I$P/include -I$P/include/freetype2 -I$P/include/harfbuzz
		-I$P/include/pixman-1 -I$P/include/libpng16 -Wno-unused-function -Wno-parentheses"
	$CC $CF -c "$here/gen/android.c" -o "$B/android.o"
	$CC $CF -c "$top/term.c" -o "$B/term.o"
	$CC $CF -c "$here/gen/graphics.c" -o "$B/graphics.o"
	$CC $CF -c "$top/rowcolumn_diacritics_helpers.c" -o "$B/rowcolumn_diacritics_helpers.o"
	for o in android term graphics rowcolumn_diacritics_helpers; do
		$TC/bin/llvm-objcopy --redefine-syms="$B/rename" "$B/$o.o"
	done
	$CC -shared -o "$O/libutcore.so" -Wl,-soname,libutcore.so "$B/android.o" "$B/term.o" \
		"$B/graphics.o" "$B/rowcolumn_diacritics_helpers.o" -L"$O" -lutdeps -lz -lm -llog \
		-Wl,-z,max-page-size=16384 -Wl,-z,defs

	$CC $CF -c "$here/host.c" -o "$B/host.o"
	$TC/bin/llvm-objcopy --redefine-syms="$B/rename" "$B/host.o"
	$CC -shared -o "$O/libuthost.so" -Wl,-soname,libuthost.so "$B/host.o" -L"$O" \
		-lutcore -lutdeps -landroid -llog -Wl,-z,max-page-size=16384
	$TC/bin/llvm-strip --strip-unneeded "$O"/*.so
	ls -l "$O"
done
