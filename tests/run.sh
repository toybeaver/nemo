#!/bin/sh
# Tests for the compiler. Usage: run.sh path/to/nemo work-directory
#
#   examples/*.nemo           must compile, link, and run with exit code 0
#   tests/run/*.nemo          must print the text in the .out file. Each
#                             test gets tests/run/prelude.nemo before it.
#   tests/syntax/ast/*.nemo   must parse to the tree in the .ast file
#   tests/sema/ast/*.nemo     must give the tree with types in the .ast file
#   tests/opt/ast/*.nemo      must give the optimized tree in the .ast file
#   tests/ssa/*.nemo          must give the SSA in the .ssa file, and the
#                             optimized SSA in the .opt file
#   tests/*/bad/*.nemo        must fail with the message in the first line,
#                             which is "# error: LINE:COLUMN: error: TEXT"
set -u

nemo=$1
work=$2
root=$(dirname "$0")/..
failed=0
count=0
mkdir -p "$work"

fail() {
    echo "FAIL: $1"
    failed=1
}

# Compile and link $1 to the program $work/$2.
build() {
    "$nemo" "$1" -o "$work/$2"
}

for f in "$root"/examples/*.nemo; do
    count=$((count + 1))
    name=example_$(basename "$f" .nemo)
    if ! build "$f" "$name"; then
        fail "$f does not compile"
    elif ! "$work/$name" >/dev/null; then
        fail "$f does not run"
    fi
done

for f in "$root"/tests/run/*.nemo; do
    name=$(basename "$f" .nemo)
    [ "$name" = prelude ] && continue
    count=$((count + 1))
    cat "$root/tests/run/prelude.nemo" "$f" >"$work/$name.nemo"
    if ! build "$work/$name.nemo" "$name"; then
        fail "$f does not compile"
    else
        "$work/$name" alpha "two words" "" last 2>&1 |
            diff -u "${f%.nemo}.out" - || fail "$f has a different output"
    fi
done

for f in "$root"/tests/*/ast/*.nemo; do
    count=$((count + 1))
    case $f in
    */syntax/*) mode=--ast ;;
    */sema/*) mode=--types ;;
    *) mode=--ast-opt ;;
    esac
    "$nemo" $mode "$f" 2>&1 | diff -u "${f%.nemo}.ast" - ||
        fail "$f has a different tree"
done

for f in "$root"/tests/ssa/*.nemo; do
    count=$((count + 1))
    "$nemo" --ssa "$f" 2>&1 | diff -u "${f%.nemo}.ssa" - ||
        fail "$f has a different SSA"
    "$nemo" --ssa-opt "$f" 2>&1 | diff -u "${f%.nemo}.opt" - ||
        fail "$f has a different optimized SSA"
done

for f in "$root"/tests/*/bad/*.nemo; do
    count=$((count + 1))
    expected=$(sed -n '1s/^# error: //p' "$f")
    if actual=$("$nemo" --asm "$f" 2>&1 >/dev/null); then
        fail "$f was accepted"
    elif [ "$actual" != "$f:$expected" ]; then
        fail "$f"
        echo "  expected: $f:$expected"
        echo "  actual:   $actual"
    fi
done

# The command. Without "-o", the program gets the name of the source file.
count=$((count + 3))
hello=$(cd "$root" && pwd)/examples/hello.nemo
command=$(cd "$(dirname "$nemo")" && pwd)/$(basename "$nemo")
"$nemo" --asm "$hello" | grep -q '^_start:' ||
    fail "--asm does not print the assembly"
(cd "$work" && rm -f hello && "$command" "$hello" &&
    [ "$(./hello)" = "hello, nemo" ]) || fail "the program has no default name"
"$nemo" --ast "$hello" -o "$work/hello.ast" | grep -q . &&
    fail "--ast with -o prints the tree"
"$nemo" --ast "$hello" | cmp -s - "$work/hello.ast" ||
    fail "--ast with -o does not write the tree to the file"

if [ "$failed" -eq 0 ]; then
    echo "nemo: all $count tests passed"
fi
exit "$failed"
