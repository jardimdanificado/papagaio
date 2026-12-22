#!/bin/sh
# CLI regression tests for $strict mode.
BIN=${1:-./papagaio}
TMPDIR=${TMPDIR:-/tmp}
WORK=$(mktemp -d "$TMPDIR/papagaio-strict.XXXXXX") || exit 1
trap 'rm -rf "$WORK"' EXIT

failures=0
STATUS=0
OUT=""
ERR=""

check() {
    name=$1
    cond=$2
    if [ "$cond" = "yes" ]; then
        printf '[PASS] %s\n' "$name"
    else
        printf '[FAIL] %s\n' "$name"
        failures=$((failures + 1))
    fi
}

yesno() {
    if "$@"; then echo yes; else echo no; fi
}

run_case() {
    "$BIN" -e "$1" >"$WORK/out" 2>"$WORK/err"
    STATUS=$?
    OUT=$(cat "$WORK/out")
    ERR=$(cat "$WORK/err")
}

run_case '$strict{$math{1 + }}'
check "strict bad math: nonzero exit" "$(yesno test "$STATUS" -ne 0)"
check "strict bad math: no stdout" "$(yesno test -z "$OUT")"
check "strict bad math: stderr prefix" "$(yesno sh -c 'printf %s "$1" | grep -q "^Error: "' sh "$ERR")"
check "strict bad math: stderr names expression" "$(yesno sh -c 'printf %s "$1" | grep -q "1 +"' sh "$ERR")"

run_case 'X$math{5 + *}Y'
check "legacy bad math: exit 0" "$(yesno test "$STATUS" -eq 0)"
check "legacy bad math: stdout" "$(yesno test "$OUT" = "XY")"
check "legacy bad math: no stderr" "$(yesno test -z "$ERR")"

run_case '$strict{$math{2 + 2}}'
check "strict valid math: exit 0" "$(yesno test "$STATUS" -eq 0)"
check "strict valid math: stdout" "$(yesno test "$OUT" = "4")"
check "strict valid math: no stderr" "$(yesno test -z "$ERR")"

run_case '$strict{$strict{$math{2 + 2}}$math{3 + 3}}'
check "nested strict: stdout" "$(yesno test "$OUT" = "46")"

run_case '$strict'
check "bare strict: literal" "$(yesno test "$OUT" = '$strict')"

printf 'HOST_INCLUDE_OK' >"$WORK/include.txt"
run_case "\$include{$WORK/include.txt}"
check "host include command" "$(yesno test "$OUT" = 'HOST_INCLUDE_OK')"

if [ "$failures" -ne 0 ]; then
    echo "$failures strict CLI test(s) failed" >&2
    exit 1
fi
echo "All strict CLI tests passed."
