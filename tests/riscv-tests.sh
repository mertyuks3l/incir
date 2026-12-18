#!/bin/sh
# Run the official RISC-V architecture tests (riscv-software-src/riscv-tests)
# on incir: every rv32ui, rv32um and rv32mi test in the "p" environment
# (physical memory, machine mode, single hart).
#
# Each test is a bare-metal program with its own trap handler. It reports by
# storing to the `tohost` symbol: 1 means pass, anything else names the
# failing test case. `incir run` turns that into its exit status.
#
# usage: tests/riscv-tests.sh path/to/incir
# Needs git, clang (with the RISC-V target) and ld.lld.
set -eu
INCIR=$(realpath "$1")
cd "$(dirname "$0")"

REPO=https://github.com/riscv-software-src/riscv-tests.git
COMMIT=43127247b7c94e73101e0b00f39b4ed5ef384311
ENV_REPO=https://github.com/riscv/riscv-test-env.git
ENV_COMMIT=a1c373ec89a3500630bafabf406108a8fc568bcc

if [ ! -d riscv-tests/isa ]; then
    git clone -q "$REPO" riscv-tests
    git -C riscv-tests checkout -q "$COMMIT"
    rm -rf riscv-tests/env
    git clone -q "$ENV_REPO" riscv-tests/env
    git -C riscv-tests/env checkout -q "$ENV_COMMIT"
fi

T=riscv-tests
OUT=../build/riscv-tests
mkdir -p "$OUT"
CC=${RISCV_CC:-clang}

# rv32mi tests left out, and why:
#   breakpoint  needs the debug trigger module (tselect/tdata1)
#   pmpaddr     needs physical memory protection
SKIP="breakpoint pmpaddr"

pass=0
fail=0
failed=""
for suite in rv32ui rv32um rv32mi; do
    for src in "$T/isa/$suite"/*.S; do
        name=$(basename "$src" .S)
        case " $SKIP " in *" $name "*) [ "$suite" = rv32mi ] && continue ;; esac
        elf="$OUT/$suite-p-$name"
        $CC --target=riscv32 -march=rv32im_zicsr_zifencei -mabi=ilp32 -static -nostdlib \
            -mno-relax -fuse-ld=lld -I"$T/env/p" -I"$T/isa/macros/scalar" \
            -Triscv-tests.ld -o "$elf" "$src"
        status=0
        "$INCIR" run -m 64K -n 1000000 "$elf" >/dev/null 2>"$elf.err" || status=$?
        if [ "$status" -eq 0 ]; then
            pass=$((pass + 1))
        else
            # The exit status is the number of the first failing test case.
            fail=$((fail + 1))
            failed="$failed $suite-p-$name(test $status)"
        fi
    done
done

echo "riscv-tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ] || { echo "failed:$failed"; exit 1; }
