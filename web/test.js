// Checks the WebAssembly build: node web/test.js (after web/build.sh).
// Every example must print exactly what the native build printed
// (tests/examples/*.out), and the machine state must be readable.
"use strict";
const fs = require("fs");
const path = require("path");
const assert = require("assert");
const I = require("./incir.js");
const root = path.join(__dirname, "..");
const wasm = fs.readFileSync(path.join(__dirname, "dist", "incir.wasm"));

(async () => {
  const vm = await I.load(wasm);
  let n = 0;

  // The examples, against the outputs saved from the native build.
  for (const f of fs.readdirSync(path.join(root, "examples")).filter((f) => f.endsWith(".s"))) {
    const name = f.slice(0, -2);
    const src = fs.readFileSync(path.join(root, "examples", f), "utf8");
    assert.deepStrictEqual(vm.load(src), [], name);
    let out = "", stop = "running";
    while (stop === "running") {
      stop = vm.run(1e6);
      out += vm.output();
    }
    const want = fs.readFileSync(path.join(root, "tests/examples", name + ".out"), "utf8");
    const status = +fs.readFileSync(path.join(root, "tests/examples", name + ".status"), "utf8");
    assert.strictEqual(stop, "exited", name);
    assert.strictEqual(out, want, name);
    assert.strictEqual(vm.exitCode(), status, name);
    n++;
  }

  // Stepping, registers, line numbers and disassembly.
  assert.deepStrictEqual(vm.load("_start:\n  li a0, 5\n  addi a0, a0, -7\n  ecall\n"), []);
  assert.strictEqual(vm.lineOf(vm.pc()), 2);
  assert.strictEqual(vm.dis(0).text, "li      a0, 5");
  assert.strictEqual(vm.dis(0, false).text, "addi    a0, zero, 5");
  assert.strictEqual(vm.step(), "running");
  assert.strictEqual(vm.reg(10), 5);
  vm.step();
  assert.strictEqual(vm.reg(10), 0xfffffffe);
  assert.strictEqual(vm.pc(), 8);
  assert.strictEqual(vm.lineOf(8), 4);
  assert.strictEqual(vm.instret(), 2);
  n++;

  // A fault with no handler stops the machine and says why.
  assert.deepStrictEqual(vm.load("  lw a0, 0(zero)\n  .word 0\n"), []);
  assert.strictEqual(vm.run(1), "running"); // address 0 is RAM here
  assert.strictEqual(vm.run(1), "fault"); // .word 0 is not an instruction
  assert.match(vm.fault(), /^illegal instruction at 0x00000004/);
  assert.deepStrictEqual(vm.load("  li t0, -16\n  lw a0, 0(t0)\n"), []);
  assert.strictEqual(vm.run(10), "fault");
  assert.match(vm.fault(), /^load access fault at 0x00000004 \(mtval 0xfffffff0\)$/);
  n++;

  // ebreak pauses, and running again continues after it.
  assert.deepStrictEqual(vm.load("_start: li a0, 1\n ebreak\n li a0, 7\n li a7, 93\n ecall\n"), []);
  assert.strictEqual(vm.run(100), "ebreak");
  assert.strictEqual(vm.run(100), "exited");
  assert.strictEqual(vm.exitCode(), 7);
  n++;

  // Errors come back with line numbers.
  const errs = vm.load("  nop\n  addi a0, a0, 4096\n  frob a1\n");
  assert.deepStrictEqual(errs.map((e) => e.line), [2, 3]);
  assert.match(errs[0].msg, /out of range/);
  n++;

  // Memory: a store shows up in the RAM view and as the last store.
  assert.deepStrictEqual(vm.load(".data\nx: .word 0\n.text\n_start: la t0, x\n li t1, 0x1234\n sw t1, 0(t0)\n"), []);
  vm.run(5);
  const L = vm.layout();
  assert.deepStrictEqual(vm.lastStore(), [L.data, 4]);
  assert.strictEqual(vm.ram()[L.data], 0x34);
  assert.ok(vm.symbols().some((s) => s.name === "x" && s.value === L.data));
  n++;

  // Output reaches the console even in an endless loop, and stdin works.
  assert.deepStrictEqual(vm.load(
    "_start: li a0, 0\n la a1, buf\n li a2, 16\n li a7, 63\n ecall\n mv a2, a0\n" +
    " li a0, 1\n li a7, 64\n ecall\n1: j 1b\n.bss\nbuf: .zero 16\n", "hi there"), []);
  assert.strictEqual(vm.run(1e6), "running");
  assert.strictEqual(vm.output(), "hi there");
  n++;

  // Loading again and again does not leak (the heap is reset per load).
  const big = fs.readFileSync(path.join(root, "examples/queens-clang.s"), "utf8");
  for (let i = 0; i < 200; i++) assert.deepStrictEqual(vm.load(big), []);
  n++;

  // The page was built with everything inlined.
  const page = fs.readFileSync(path.join(__dirname, "dist", "index.html"), "utf8");
  assert.ok(!page.includes("__INCIR_WASM_BASE64__") && !page.includes("/*INCIR_JS*/"));
  assert.ok(page.includes('"name": "queens-clang"'));
  n++;

  console.log(`web tests: ${n} passed`);
})().catch((e) => {
  console.error(e);
  process.exit(1);
});
