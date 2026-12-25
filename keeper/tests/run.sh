#!/bin/sh
# The keeper's and ut-attach's tests, a class of them at a time in a process of its own, some at once.
#
#   sh keeper/tests/run.sh         about two minutes
#   sh keeper/tests/run.sh long    a gigabyte of output, a client that stops for a minute, minutes of random bytes
#
# Twice: as they are, with the sandbox; and with the address and undefined-behaviour sanitizers, which cannot be had
# together with it. Then random bytes. Needs python3 and, for the tests with real programs, less, nvim, htop and tmux.
# JOBS: how many at once (4). OUT: a folder for what they say, kept; else it is kept only if something is wrong.
cd "$(dirname "$0")" || exit 1
out=${OUT:-$(mktemp -d /tmp/utk-out-XXXXXX)}
mkdir -p "$out"
seconds=15
[ "$1" = long ] && export UT_LONG=1 && seconds=300
# The sanitizer keeps what was freed, 256 MiB of it if nobody says less: that would look like a keeper that grows.
export PYTHONDONTWRITEBYTECODE=1 ASAN_OPTIONS=detect_leaks=0:quarantine_size_mb=16
bad=0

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
			echo "ok    '"$1"' {} ($(sed -n "s/^Ran \([0-9]* tests*\).*/\1/p; s/^OK (\(.*\))/\1/p" "'"$out/$1"'-{}" | paste -s -d ,))"
		else
			echo "WRONG '"$1"' {}, see '"$out/$1"'-{}"
			exit 1
		fi' || bad=1
}

# once NAME COMMAND...
once() {
	name=$1
	shift
	if "$@" > "$out/$name" 2>&1; then
		echo "ok    $name: $(tail -n 1 "$out/$name")"
	else
		echo "WRONG $name, see $out/$name"
		bad=1
	fi
}

run plain ut-keeper ut-attach "--sandbox full"
run sanitized ut-keeper-san ut-attach-san "--sandbox off"
once fuzz-view ../obj-san/fuzz-view "$seconds"
once fuzz python3 fuzz.py "$seconds"
once fuzz-attach python3 fuzz-attach.py "$seconds"

[ $bad = 0 ] || exit 1
[ -n "$OUT" ] || rm -rf "$out"
echo good
