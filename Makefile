# incir - a RISC-V RV32IM emulator, assembler and disassembler
#
#   make                  build ./build/incir
#   make test             unit tests + example programs
#   make test-all         also the official riscv-tests, LLVM cross-checks
#                         and C programs (needs clang and ld.lld)
#   make SANITIZE=1 test  build and test with AddressSanitizer + UBSan
#   make web              build the browser demo into web/dist

CC      ?= cc
CFLAGS  ?= -O2 -g
STD      = -std=c11 -D_POSIX_C_SOURCE=200809L
WARN     = -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
           -Wpointer-arith -Wformat=2 -Wno-format-nonliteral

ifeq ($(SANITIZE),1)
  CFLAGS  += -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
  LDFLAGS += -fsanitize=address,undefined
  BUILD   ?= build-san
endif
ifeq ($(WERROR),1)
  WARN += -Werror
endif

BUILD   ?= build
LIB_SRC  = src/cpu.c src/asm.c src/disasm.c src/elf.c
LIB_OBJ  = $(LIB_SRC:src/%.c=$(BUILD)/obj/%.o)
MAIN_OBJ = $(BUILD)/obj/main.o
TEST_OBJ = $(BUILD)/obj/test/unit.o

BIN      = $(BUILD)/incir
TEST_BIN = $(BUILD)/unit-tests

.PHONY: all test test-all unit examples riscv-tests llvm-check c-programs web format format-check clean

all: $(BIN)

$(BIN): $(LIB_OBJ) $(MAIN_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^

$(TEST_BIN): $(LIB_OBJ) $(TEST_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^

$(BUILD)/obj/%.o: src/%.c src/incir.h
	@mkdir -p $(dir $@)
	$(CC) $(STD) $(WARN) $(CFLAGS) -c -o $@ $<

$(BUILD)/obj/test/%.o: tests/unit/%.c src/incir.h
	@mkdir -p $(dir $@)
	$(CC) $(STD) $(WARN) $(CFLAGS) -Isrc -c -o $@ $<

unit: $(TEST_BIN)
	./$(TEST_BIN)

examples: $(BIN)
	./tests/examples.sh ./$(BIN)

test: unit examples

# Official RISC-V architecture tests (rv32ui, rv32um, rv32mi), built with
# clang and ld.lld. The suite is cloned into tests/riscv-tests on first use.
riscv-tests: $(BIN)
	./tests/riscv-tests.sh ./$(BIN)

# Encodings and disassembly checked against LLVM's assembler and objdump.
llvm-check: $(BIN)
	python3 tests/llvm-check.py ./$(BIN)

# C programs cross-compiled with clang: output must match a native build.
c-programs: $(BIN)
	./tests/c/run.sh ./$(BIN)

test-all: test riscv-tests llvm-check c-programs

web:
	./web/build.sh
	node web/test.js

format:
	clang-format -i src/*.c src/*.h tests/unit/*.c tests/c/*.c web/*.c

format-check:
	clang-format --dry-run -Werror src/*.c src/*.h tests/unit/*.c tests/c/*.c web/*.c

clean:
	rm -rf build build-san web/dist
