#!/bin/sh
# Compiles each C program for this machine and for RISC-V, twice: once
# linked by clang and lld into an ELF, once as clang's assembly output that
# incir assembles itself. All three must print the same thing and exit the
# same way.
# Needs clang with the riscv32 target and ld.lld.
set -u
INCIR=${1:-./build/incir}
CLANG=${CLANG:-clang}
CC=${CC:-cc}
dir=tests/c
out=build/c
mkdir -p "$out"
pass=0
fail=0
for opt in -O0 -O2 -Os; do
    for src in "$dir"/*.c; do
        name=$(basename "$src" .c)
        case $name in rt_*) continue ;; esac
        rv="$out/$name$opt.elf"
        native="$out/$name$opt.native"
        if ! $CLANG --target=riscv32 -march=rv32im -mabi=ilp32 $opt -ffreestanding -nostdlib \
            -fno-stack-protector -fuse-ld=lld -static -Wl,-T,$dir/link.ld -o "$rv" \
            "$src" $dir/rt_common.c $dir/rt_riscv.c; then
            fail=$((fail + 1))
            continue
        fi
        $CC $opt -o "$native" "$src" $dir/rt_common.c $dir/rt_native.c || {
            fail=$((fail + 1))
            continue
        }
        timeout 60 "$native" > "$native.out"
        want=$?
        timeout 120 "$INCIR" run -n 2000000000 "$rv" > "$rv.out"
        got=$?
        if [ "$got" = "$want" ] && cmp -s "$rv.out" "$native.out"; then
            pass=$((pass + 1))
        else
            fail=$((fail + 1))
            echo "FAIL $name $opt (exit $got, native $want)"
            diff "$native.out" "$rv.out" | head -10
        fi

        # Same program, but compiled to assembly and assembled by incir itself.
        asm="$out/$name$opt.s"
        printf '#include "%s.c"\n#include "rt_common.c"\n#include "rt_riscv.c"\n' "$name" \
            > "$out/$name-all.c"
        if ! $CLANG --target=riscv32 -march=rv32im -mabi=ilp32 $opt -ffreestanding \
            -fno-stack-protector -mno-relax -I"$dir" -S -o "$asm" "$out/$name-all.c"; then
            fail=$((fail + 1))
            continue
        fi
        timeout 120 "$INCIR" run -n 2000000000 "$asm" > "$asm.out"
        got=$?
        if [ "$got" = "$want" ] && cmp -s "$asm.out" "$native.out"; then
            pass=$((pass + 1))
        else
            fail=$((fail + 1))
            echo "FAIL $name $opt via incir asm (exit $got, native $want)"
            diff "$native.out" "$asm.out" | head -10
        fi
    done
done
echo "c-programs: $pass passed, $fail failed"
[ "$fail" = 0 ]
