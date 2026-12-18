#!/bin/sh
# Runs every program in examples/ and compares its output and exit status
# with the saved copies in tests/examples/.
set -u
INCIR=${1:-./build/incir}
pass=0
fail=0
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
for src in examples/*.s; do
    name=$(basename "$src" .s)
    "$INCIR" run -n 10000000 "$src" > "$tmp"
    status=$?
    want=$(cat "tests/examples/$name.status")
    if cmp -s "$tmp" "tests/examples/$name.out" && [ "$status" = "$want" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL $name (exit $status, want $want)"
        diff "tests/examples/$name.out" "$tmp" | head -20
    fi
    # The listing must also assemble cleanly.
    "$INCIR" asm "$src" -o /dev/null || { fail=$((fail + 1)); echo "FAIL $name (asm)"; }
done
echo "examples: $pass passed, $fail failed"
[ "$fail" = 0 ]
