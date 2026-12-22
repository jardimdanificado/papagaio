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

run_case '$strict{$L$list{,}$fold{seed}}'
check "strict malformed fold: nonzero exit" "$(yesno test "$STATUS" -ne 0)"
check "strict malformed fold: no stdout" "$(yesno test -z "$OUT")"
check "strict malformed fold: stderr names operation" "$(yesno sh -c 'printf %s "$1" | grep -q "^Error: .*fold"' sh "$ERR")"

run_case 'X$L$list{,}$fold{seed}Y'
check "permissive fold: exit 0" "$(yesno test "$STATUS" -eq 0)"
check "permissive fold: stdout" "$(yesno test "$OUT" = "XY")"
check "permissive fold: no stderr" "$(yesno test -z "$ERR")"

run_case '$strict{$A$from{x,x}$B$from{x,x,x}$A$list{,}$fold{}{$acc$list{,}$append{$B}}}'
check "strict unary product: exit 0" "$(yesno test "$STATUS" -eq 0)"
check "strict unary product: stdout" "$(yesno test "$OUT" = "x,x,x,x,x,x")"
check "strict unary product: no stderr" "$(yesno test -z "$ERR")"

run_case '$L$from{a,b}$strict{$strict{$L$list{,}$head}$L$list{,}$tail}'
check "nested strict: stdout" "$(yesno test "$OUT" = "ab")"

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
