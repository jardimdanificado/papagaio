#!/bin/sh
set -eu
bin=${1:-./papagaio}
plugin=${2:-./integers.so}
load="\$import{$plugin}"
work=$(mktemp -d "${TMPDIR:-/tmp}/papagaio-integers.XXXXXX")
trap 'rm -rf "$work"' EXIT

check() {
    actual=$("$bin" -e "$load$1")
    if [ "$actual" != "$2" ]; then
        echo "$1: got '$actual', expected '$2'" >&2
        exit 1
    fi
}

reject() {
    if "$bin" -e "$load$1" >"$work/out" 2>"$work/err"; then
        echo "unexpected success: $1" >&2
        exit 1
    fi
    test ! -s "$work/out"
    grep -Fq "$2" "$work/err"
}

test "$("$bin" -e '$add{2}{3}')" = '$add{2}{3}'
check '$math{1+2}' '$math{1+2}'
check '$a$from{10}$b$from{3}$add{$a}{$b}|$sub{$b}{$a}|$mul{$add{$a}{$b}}{2}' '13|-7|26'
check '$div{-7}{3}|$mod{-7}{3}|$mul{ -4 }{+6}|$add{008}{1}' '-2|-1|-24|9'
check '$eq{02}{2}|$ne{2}{2}|$lt{-2}{-1}|$le{2}{2}|$gt{1}{2}|$ge{3}{3}' '1||1|1||1'
check '$and{$lt{3}{8}}{$not{$eq{1}{2}}}$then{yes}$else{$div{1}{0}}' yes
check '$or{0}{$ne{2}{2}}$then{$div{1}{0}}$else{no}' no
check '$eq{$mod{8}{2}}{0}$then {even}$else{odd}' even
check '$range{4}|$range{-2}{2}|$range{5}{-2}{-2}|$range{0}|$range{3}{1}' '0,1,2,3|-2,-1,0,1|5,3,1,-1||'
check '$L$from{$range{5}}$L$list{,}$filter{$eq{$mod{$item}{2}}{0}}|$L$list{,}$map{$mul{$item}{$item}}|$L$list{,}$fold{0}{$add{$acc}{$item}}' '0,2,4|0,1,4,9,16|10'
check '$seed{42}$random{0}{255},$random{0}{255}|$seed{42}$random{0}{255},$random{0}{255}|$random{-9}{-9}' '149,3|149,3|-9'
check '$priority$0{$X$from{$mul{3}{4}}}$add{$X}{1}' 13
check '$mod{-9223372036854775808}{-1}|$range{-9223372036854775808}{9223372036854775807}{9223372036854775807}' '0|-9223372036854775808,-1,9223372036854775806'
reject '$add{1}' 'expected 2 arguments'
reject '$mul{12px}{1}' 'integer'
reject '$div{5}{0}' 'division by zero'
reject '$add{5}{$mod{2}{0}}' '$mod: division by zero'
reject '$mul{-9223372036854775808}{-1}' 'overflow'
reject '$div{-9223372036854775808}{-1}' 'overflow'
reject '$add{9223372036854775807}{1}' 'overflow'
reject '$sub{-9223372036854775808}{1}' 'overflow'
reject '$range{0}{1}{0}' 'step'
reject '$range{1000001}' 'exceeds'
reject '$random{10}{2}' 'minimum'
echo 'Integer plugin: arithmetic, flow, lists, seed and errors passed.'
