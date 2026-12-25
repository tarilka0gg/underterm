#!/bin/sh
# The keeper's and ut-attach's tests, a class of them at a time in a process of its own, some at once.
#
#   sh keeper/tests/run.sh         about two minutes
#   sh keeper/tests/run.sh long    a gigabyte of output, a client that stops for a minute, minutes of random bytes
#
# Twice: as they are, with the sandbox; and with the address and undefined-behaviour sanitizers, which cannot be had
# together with it. Needs python3 and, for the tests with real programs, less, nvim, htop and tmux.
cd "$(dirname "$0")" || exit 1
out=${OUT:-$(mktemp -d /tmp/utk-out-XXXXXX)}
mkdir -p "$out"
[ "$1" = long ] && export UT_LONG=1
export PYTHONDONTWRITEBYTECODE=1 ASAN_OPTIONS=detect_leaks=0

all() {
	for f in test_*.py; do
		sed -n "s/^class \([A-Za-z]*\)(unittest.TestCase).*/${f%.py}.\1/p" "$f"
	done
}

# run NAME KEEPER ATTACH OPTIONS
run() {
	export UT_KEEPER="$PWD/../$2" UT_ATTACH="$PWD/../$3" UT_KEEPER_OPTIONS="$4"
	all | xargs -P "${JOBS:-4}" -I{} sh -c '
		if python3 -m unittest {} > "'"$out/$1"'-{}" 2>&1; then
			echo "ok    '"$1"' {} ($(sed -n "s/^Ran \([0-9]* tests*\).*/\1/p" "'"$out/$1"'-{}"))"
		else
			echo "WRONG '"$1"' {}, see '"$out/$1"'-{}"
			exit 1
		fi'
}

run plain ut-keeper ut-attach "--sandbox full"
one=$?
run sanitized ut-keeper-san ut-attach-san "--sandbox off"
two=$?
[ $one = 0 ] && [ $two = 0 ] || exit 1
[ -n "$OUT" ] || rm -rf "$out"
echo good
