#!/bin/sh
# Tests for lalrgen. Usage: run.sh path/to/lalrgen output-directory
set -u

gen=$1
out=$2
src=$(dirname "$0")
cc=${CC:-cc}
cflags=${CFLAGS:--std=c99 -Wall -Wextra -pedantic}
failed=0

mkdir -p "$out"

fail() {
    echo "FAIL: $1"
    failed=1
}

# check NAME EXPECTED COMMAND...: the output of the command must be EXPECTED.
check() {
    name=$1
    expected=$2
    shift 2
    actual=$("$@" 2>&1)
    if [ "$actual" != "$expected" ]; then
        fail "$name"
        echo "  expected: $expected"
        echo "  actual:   $actual"
    fi
}

# reject GRAMMAR TEXT: lalrgen must fail and its output must contain TEXT.
reject() {
    if actual=$("$gen" -o "$out/reject.c" -H "$out/reject.h" "$src/$1" 2>&1); then
        fail "$1 was accepted"
    elif ! printf '%s\n' "$actual" | grep -q "$2"; then
        fail "$1 does not report: $2"
        echo "  actual:   $actual"
    fi
}

# Runtime test: generate, compile and run the calculator.
if "$gen" -o "$out/calc.gen.c" -H "$out/calc.gen.h" -r "$out/calc.report" \
        "$src/calc.grammar" &&
    $cc $cflags -Werror -I"$out" -o "$out/calc" "$out/calc.gen.c" \
        "$src/calc_main.c"; then
    check precedence "7" "$out/calc" "1 + 2 * 3"
    check parentheses "9" "$out/calc" "(1 + 2) * 3"
    check left-assoc "-5" "$out/calc" "2 - 3 - 4"
    check division "2" "$out/calc" "20 / 5 / 2"
    check unary-minus "-6" "$out/calc" "-2 * 3"
    check double-minus "0" "$out/calc" "-2 - -2"
    check empty-rule "1" "$out/calc" "1 ;;"
    check deep-stack "200" "$out/calc" "$(awk 'BEGIN {
        for (i = 0; i < 200; i++) printf "(1 + "
        printf "0"
        for (i = 0; i < 200; i++) printf ")"
    }')"
    check error-eof "syntax error: unexpected end of input, expected number, -, (" \
        "$out/calc" "1 +"
    # The state after a number is the same in and out of parentheses, thus
    # the list also has ")". This is usual for LALR(1).
    check error-token \
        "syntax error: unexpected number, expected end of input, +, -, *, /, ), ;" \
        "$out/calc" "1 2"
    check error-lexer "bad character '?'" "$out/calc" "1 ?"
else
    fail "calc does not build"
fi

# Generator tests.
if ! "$gen" -o "$out/lvalue.c" -H "$out/lvalue.h" "$src/lvalue.grammar"; then
    fail "lvalue.grammar was rejected"
fi
if ! "$gen" -o "$out/cmp.c" -H "$out/cmp.h" -r "$out/cmp.report" \
        "$src/nonassoc.grammar"; then
    fail "nonassoc.grammar was rejected"
elif ! $cc $cflags -Werror -c -o "$out/cmp.o" "$out/cmp.c"; then
    fail "cmp.c does not compile"
fi
reject not_lalr.grammar "reduce/reduce conflict on token"
reject ambiguous.grammar "shift/reduce conflict on token PLUS"

if [ "$failed" -eq 0 ]; then
    echo "lalrgen: all tests passed"
fi
exit "$failed"
