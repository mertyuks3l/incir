# incir

[![CI](https://github.com/mertyuks3l/incir/actions/workflows/ci.yml/badge.svg)](https://github.com/mertyuks3l/incir/actions/workflows/ci.yml)

A RISC-V emulator, assembler and disassembler, written from scratch in C.

**Try it in your browser: [incir.mert-yuksel.com](https://incir.mert-yuksel.com)**. Write RISC-V
assembly and step through it while the registers, disassembly and memory update. The page runs
incir's own C code, compiled to WebAssembly.

```
$ make
$ ./build/incir run examples/hello.s
Hello from RISC-V!
$ ./build/incir run examples/primes.s
2 3 5 7 11 13 17 19 23 29 31 37 41 43 47 53 59 61 67 71 73 79 83 89 97
$ ./build/incir asm examples/hello.s -o hello.bin -l | head -4
_start:
  00000000  00100513  li      a0, 1                             # line 12
  00000004  00000597  auipc   a1, 0x0                           # line 13
  00000008  02c58593  addi    a1, a1, 44                        # line 13
```

## What it does

- **Emulator.** Runs 32-bit RISC-V: the base integer set and multiply/divide (RV32IM), control and
  status registers (Zicsr), machine and user privilege modes, and traps through `mtvec` with
  `mepc`, `mcause`, `mtval` and `mret`. About 150 million instructions per second on one core.
- **Assembler.** Two passes, GNU syntax, the directives compilers emit, `%hi`/`%lo`/`%pcrel_hi`/
  `%pcrel_lo`, numeric local labels (`1b`, `1f`), `.equ` expressions and about 40 pseudo-instructions.
  It assembles `clang -S` output unchanged, and produces the same bytes as LLVM's assembler.
- **Disassembler.** Prints what `llvm-objdump` prints, with or without aliases like `li`, `ret` and
  `beqz`, and labels branch targets with symbols.
- **ELF loader.** Runs static executables built by GCC or clang, sets `gp` from
  `__global_pointer$`, and supports the `tohost` convention of the official test suite.

Programs without a trap handler reach the host with `ecall` and Linux syscall numbers in `a7`:
`write` (64), `read` (63) and `exit` (93). `incir run` exits with the program's exit code.

## Usage

```
incir run [options] FILE   run an assembly file (.s) or RV32 ELF executable
    -t, --trace            print each instruction to stderr as it runs
    -r, --regs             print the registers when the program stops
    -s, --stats            print instruction count and speed to stderr
    -m, --memory SIZE      RAM size, e.g. 64K, 16M (default 16M)
    -n, --max-steps N      stop after N instructions
incir asm FILE -o OUT      assemble to a flat binary (text, then data)
    -l, --listing          print address, encoding and source line
incir dis [options] FILE   disassemble an ELF, an assembly file, or raw words
    --no-aliases           print base instructions only (addi, not li)
    --raw ADDR             FILE is a flat binary loaded at ADDR
```

A C program, compiled by clang and run without a C library:

```
$ clang --target=riscv32 -march=rv32im -mabi=ilp32 -O2 -S -mno-relax \
        -fno-asynchronous-unwind-tables -o queens.s examples/queens.c
$ ./build/incir run queens.s
1 queens: 1
...
9 queens: 352
```

When an assembly file has `main` but no `_start`, incir adds a `_start` that calls `main` and
exits with its return value.

## Examples

| File | Shows |
| --- | --- |
| [hello.s](examples/hello.s) | `write` and `exit`, a string length from `.equ len, . - msg` |
| [fib.s](examples/fib.s) | a loop, a function call and integer-to-text with `divu`/`remu` |
| [primes.s](examples/primes.s) | the sieve of Eratosthenes over a `.bss` array |
| [sort.s](examples/sort.s) | insertion sort on signed words, checked through the exit status |
| [factorial.s](examples/factorial.s) | recursion with a stack frame |
| [traps.s](examples/traps.s) | a machine-mode trap handler serving a user-mode program |
| [queens-clang.s](examples/queens-clang.s) | [queens.c](examples/queens.c) compiled by clang, unedited |

## How it works

- `src/cpu.c`: fetch, decode with a switch on the opcode, execute against one flat block of RAM.
  Loads and stores are bounds-checked; misaligned data accesses work, misaligned jumps trap.
  Division by zero and `INT_MIN / -1` give the results the spec defines, without trapping.
  Exceptions go to `mtvec` when a handler is installed and stop the run when there is none.
- `src/asm.c`: the first pass lays out text, data and bss and records labels; the second emits
  bytes. `li` can take one instruction or two, so its size is decided in the first pass and
  kept. An expression that refers to data, like `len = . - msg`, is evaluated with two different
  trial addresses for the data section; if both agree it doesn't depend on the layout, and
  `li a2, len` stays one instruction. `li` picks LLVM's sequences, including `addi` + `slli` for
  values like 2048. Errors name the line and the offending text, and the assembler keeps going
  to report the rest.
- `src/disasm.c`: decoding that rejects reserved encodings exactly where LLVM does.
- `src/elf.c`: checks headers and segment bounds before trusting anything in the file.
- `src/main.c`: the command line. Everything else uses no operating system services, which is
  what lets [web/](web) compile the same four files to WebAssembly with plain
  `clang --target=wasm32`: no Emscripten, no WASI, no libc.

## Testing

`make test-all` runs everything below; CI runs it on every push with gcc and clang.

- **Official riscv-tests:** all 65 rv32ui, rv32um and rv32mi tests pass (`breakpoint` and
  `pmpaddr` need a debug module and PMP, which incir doesn't have).
- **LLVM, encodings:** 4,000 random instructions and pseudo-instructions assembled by `llvm-mc`
  and by incir give identical bytes.
- **LLVM, disassembly:** 200,000 random words disassembled by `llvm-objdump` and by incir agree
  on every line (validity, mnemonic, operands).
- **C programs:** SHA-256, three sorting algorithms, N-queens, a fixed-point Mandelbrot and a
  small bytecode VM, compiled by clang at `-O0`, `-O2` and `-Os`, must print exactly what the
  native build prints. Each runs twice: linked by lld into an ELF, and as clang's assembly
  output, assembled by incir.
- **Unit tests:** 228 checks of instruction semantics, traps, user mode, encodings, `li`
  sizes, layout and error messages, plus a 300,000-word disassemble-and-reassemble round trip.
- **Sanitizers and fuzzing:** the tests run under AddressSanitizer and UBSan. The assembler, the
  CPU and the ELF loader were fuzzed with random sources, random instruction streams and
  corrupted ELF files.
- **Browser build:** `make web` builds the page and checks that every example prints the same
  thing in WebAssembly as natively.

## Build

Needs a C11 compiler and `make`. `make test-all` also needs clang with the RISC-V target,
`ld.lld`, the LLVM tools and Python 3; `make web` needs clang, `wasm-ld` and Node.

```
make                  # ./build/incir
make test             # unit tests and example programs
make test-all         # also riscv-tests, the LLVM checks and the C programs
make SANITIZE=1 test  # under ASan and UBSan
make web              # web/dist/index.html, one self-contained page
```

## Limits

One hart and no interrupts, so `wfi` stops the program. No compressed instructions (C),
atomics (A), floating point (F, D), supervisor mode or virtual memory, so it can't boot Linux.
The assembler reads one file at a time, and `call`/`tail` assemble to a single `jal` (±1 MiB).

## License

MIT. See [LICENSE](LICENSE).
