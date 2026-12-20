#!/bin/sh
# Builds what the Android library needs (FreeType, HarfBuzz, fontconfig with
# expat, pixman, libpng) for each ABI, as static libraries in
# $UT_ANDROID/<abi>/prefix. Sources come from $DISTDIR (tarballs checked
# against their release checksums, as a distribution fetches them).
#   ANDROID_NDK=/path/to/ndk DISTDIR=/var/cache/distfiles sh android/deps.sh [abi...]
set -eu
: "${ANDROID_NDK:?set ANDROID_NDK}"
: "${DISTDIR:=/var/cache/distfiles}"
: "${UT_ANDROID:=$HOME/.cache/underterm-android}"
API=26
FREETYPE=freetype-2.15.0 HARFBUZZ=harfbuzz-12.3.2 PIXMAN=pixman-0.46.4
LIBPNG=libpng-1.6.59 EXPAT=expat-2.10.0 FONTCONFIG=fontconfig-2.18.3
TC=$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64
J=$(nproc)

[ $# -gt 0 ] || set -- arm64-v8a x86_64
for abi; do
	case $abi in
	arm64-v8a) triple=aarch64-linux-android cpu=aarch64 fam=aarch64 ;;
	x86_64) triple=x86_64-linux-android cpu=x86_64 fam=x86_64 ;;
	*) echo "unknown abi $abi"; exit 1 ;;
	esac
	B=$UT_ANDROID/$abi; P=$B/prefix
	mkdir -p "$B/src" "$P"
	for t in $FREETYPE $HARFBUZZ $PIXMAN $LIBPNG $EXPAT $FONTCONFIG; do
		[ -d "$B/src/$t" ] || tar -C "$B/src" -xf "$DISTDIR/$t.tar.xz"
	done
	cat > "$B/cross.txt" <<CROSS
[binaries]
c = '$TC/bin/$triple$API-clang'
cpp = '$TC/bin/$triple$API-clang++'
ar = '$TC/bin/llvm-ar'
strip = '$TC/bin/llvm-strip'
pkg-config = 'pkg-config'
[properties]
pkg_config_libdir = '$P/lib/pkgconfig'
[built-in options]
c_args = ['-fPIC', '-O2']
cpp_args = ['-fPIC', '-O2', '-fno-exceptions', '-fno-rtti']
default_library = 'static'
prefix = '$P'
libdir = 'lib'
[host_machine]
system = 'android'
cpu_family = '$fam'
cpu = '$cpu'
endian = 'little'
CROSS
	export PKG_CONFIG_LIBDIR="$P/lib/pkgconfig" PKG_CONFIG_PATH=
	# the NDK's zlib, for the libraries that ask pkg-config for it (libpng's .pc does)
	mkdir -p "$P/lib/pkgconfig"
	zv=$(sed -n 's/^#define ZLIB_VERSION "\(.*\)"/\1/p' "$TC/sysroot/usr/include/zlib.h")
	printf 'Name: zlib\nDescription: zlib of the NDK\nVersion: %s\nLibs: -lz\nCflags:\n' "$zv" > "$P/lib/pkgconfig/zlib.pc"
	ms() { # meson project, then its options
		d=$1; shift
		[ -f "$P/.done-$d" ] && return
		rm -rf "$B/build-$d"
		meson setup "$B/build-$d" "$B/src/$d" --cross-file "$B/cross.txt" --buildtype=release --wrap-mode=nodownload "$@" >"$B/log-$d" 2>&1 || { tail -30 "$B/log-$d"; exit 1; }
		ninja -C "$B/build-$d" -j$J install >>"$B/log-$d" 2>&1 || { tail -30 "$B/log-$d"; exit 1; }
		touch "$P/.done-$d"
	}
	cm() {
		d=$1; shift
		[ -f "$P/.done-$d" ] && return
		rm -rf "$B/build-$d"
		cmake -S "$B/src/$d" -B "$B/build-$d" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
			-DANDROID_ABI=$abi -DANDROID_PLATFORM=$API -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$P" \
			-DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF "$@" >"$B/log-$d" 2>&1 || { tail -30 "$B/log-$d"; exit 1; }
		ninja -C "$B/build-$d" -j$J install >>"$B/log-$d" 2>&1 || { tail -30 "$B/log-$d"; exit 1; }
		touch "$P/.done-$d"
	}
	cm $LIBPNG -DPNG_SHARED=OFF -DPNG_STATIC=ON -DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DPNG_FRAMEWORK=OFF
	cm $EXPAT -DEXPAT_SHARED_LIBS=OFF -DEXPAT_BUILD_TOOLS=OFF -DEXPAT_BUILD_EXAMPLES=OFF -DEXPAT_BUILD_TESTS=OFF -DEXPAT_BUILD_DOCS=OFF
	ms $FREETYPE -Dbrotli=disabled -Dbzip2=disabled -Dharfbuzz=disabled -Dpng=enabled -Dzlib=system
	ms $HARFBUZZ -Dfreetype=enabled -Dglib=disabled -Dgobject=disabled -Dcairo=disabled -Dicu=disabled \
		-Dtests=disabled -Dutilities=disabled -Ddocs=disabled -Dintrospection=disabled -Dchafa=disabled
	ms $PIXMAN -Dgtk=disabled -Dlibpng=disabled -Dtests=disabled -Ddemos=disabled -Dopenmp=disabled
	ms $FONTCONFIG -Ddoc=disabled -Dtests=disabled -Dtools=disabled -Dcache-build=disabled -Dnls=disabled -Dxml-backend=expat
	echo "$abi: $(ls "$P/lib"/*.a | wc -l) libraries in $P/lib"
done
