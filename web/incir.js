// incir.js - drives incir.wasm: assemble, run, step, and read the machine back.
// The first half is a small wrapper that also runs in Node (web/test.js); the
// second half is the page: editor, registers, disassembly, memory, console.
"use strict";
(function (root) {
  const enc = new TextEncoder();
  const STOP = ["running", "exited", "ebreak", "fault", "wfi"];
  const REGS = ["zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1",
    "a2", "a3", "a4", "a5", "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9",
    "s10", "s11", "t3", "t4", "t5", "t6"];

  async function load(wasmBytes) {
    const { instance } = await WebAssembly.instantiate(wasmBytes, {});
    const x = instance.exports;
    const mem = () => new Uint8Array(x.memory.buffer);
    const cstr = (p) => {
      const m = mem();
      let e = p;
      while (m[e]) e++;
      return new TextDecoder().decode(m.subarray(p, e));
    };
    const out = new TextDecoder();
    return {
      REGS,
      STOP,
      // Assemble and load. Returns [] or a list of {line, msg}.
      load(src, stdin = "") {
        const b = enc.encode(src);
        if (b.length > x.src_max()) return [{ line: 0, msg: "source is larger than 256 KiB" }];
        mem().set(b, x.src_ptr());
        const ib = enc.encode(stdin).subarray(0, x.in_max());
        mem().set(ib, x.in_ptr());
        out.decode(); // reset a half-finished UTF-8 sequence
        const n = x.load(b.length, ib.length);
        if (n === 0) return [];
        if (n < 0) return [{ line: 0, msg: "out of memory" }];
        return cstr(x.text_ptr()).split("\n").filter(Boolean).map((l) => {
          const m = /^line (\d+): (.*)$/.exec(l);
          return m ? { line: +m[1], msg: m[2] } : { line: 0, msg: l };
        });
      },
      run: (n) => STOP[x.run(n)],
      step: () => STOP[x.step()],
      reg: (i) => x.reg(i) >>> 0,
      regs: () => Array.from({ length: 32 }, (_, i) => x.reg(i) >>> 0),
      pc: () => x.pc() >>> 0,
      priv: () => x.priv(),
      instret: () => x.instret(),
      exitCode: () => x.exit_code(),
      fault: () => cstr(x.fault_text()),
      lastStore: () => [x.last_store() >>> 0, x.last_store_len()],
      csr: (n) => x.csr(n) >>> 0,
      lineOf: (addr) => x.line_of(addr),
      layout: () => ({
        text: x.text_size(), data: x.data_addr() >>> 0, dataSize: x.data_size(),
        bss: x.bss_addr() >>> 0, bssSize: x.bss_size(), entry: x.entry() >>> 0,
      }),
      dis(addr, aliases = true) {
        const ok = x.dis(addr, aliases ? 1 : 0);
        return { ok: !!ok, text: cstr(x.text_ptr()), word: x.word_at(addr) >>> 0 };
      },
      symAt: (addr) => (x.sym_at(addr) ? cstr(x.text_ptr()) : null),
      symbols() {
        const s = [];
        for (let i = 0; i < x.nsyms(); i++) s.push({ name: cstr(x.sym_name(i)), value: x.sym_value(i) >>> 0 });
        return s;
      },
      // Guest RAM as a view (valid until the next call that may allocate).
      ram: () => mem().subarray(x.ram_ptr(), x.ram_ptr() + x.ram_size()),
      // Program output since the last call.
      output() {
        const n = x.con_len();
        const s = out.decode(mem().subarray(x.con_ptr(), x.con_ptr() + n), { stream: true });
        x.con_clear();
        return s;
      },
      version: () => cstr(x.version()),
    };
  }

  const api = { load, REGS, STOP };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  root.Incir = api;
  if (typeof document === "undefined") return;

  /* ---------------------------------------------------------------------- */
  /* The page                                                               */
  /* ---------------------------------------------------------------------- */

  const $ = (id) => document.getElementById(id);
  const hex = (v, n = 8) => (v >>> 0).toString(16).padStart(n, "0");
  const esc = (s) => s.replace(/[&<>]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;" })[c]);
  const EXAMPLES = root.INCIR_EXAMPLES || [];
  const NOTES = {
    hello: "write and exit system calls, a string in .data and its length from an .equ",
    fib: "a loop, a function call and integer to text with divu and remu",
    primes: "the sieve of Eratosthenes, with byte loads and stores into .bss",
    sort: "insertion sort on signed words; the exit status says whether it worked",
    factorial: "recursion with a real stack frame; step through and watch sp and ra",
    traps: "machine mode installs a trap handler, mret drops to user mode, ecalls and an illegal instruction come back through mcause",
    "queens-clang": "C compiled by clang -O2, assembled here unchanged (source in examples/queens.c)",
  };

  let vm = null;
  let loadedSrc = null; // source text that is currently assembled
  let errors = [];
  let state = "idle"; // idle | ready | running | paused | done
  let prevRegs = new Array(32).fill(0);
  let changed = new Set();
  let timer = 0;
  let memAddr = null; // null: follow the data section
  let lastRunStart = 0, lastRunCount = 0;

  const src = $("src"), gut = $("gut"), hl = $("hl"), con = $("con");

  function setStatus(text, cls = "") {
    $("state").textContent = text;
    $("state").className = cls;
  }

  function print(text, cls) {
    const span = document.createElement("span");
    if (cls) span.className = cls;
    span.textContent = text;
    con.appendChild(span);
    while (con.childNodes.length > 400) con.removeChild(con.firstChild);
    con.scrollTop = con.scrollHeight;
  }

  /* Editor ---------------------------------------------------------------- */

  const lineHeight = () => parseFloat(getComputedStyle(src).lineHeight);

  function gutter() {
    const n = src.value.split("\n").length;
    const bad = new Set(errors.map((e) => e.line));
    let s = "";
    for (let i = 1; i <= n; i++) s += (bad.has(i) ? '<b class="bad">' + i + "</b>" : i) + "\n";
    gut.innerHTML = s;
    gut.scrollTop = src.scrollTop;
    placeHighlight();
  }

  let curLine = 0;
  function placeHighlight() {
    if (!curLine) {
      hl.hidden = true;
      return;
    }
    hl.hidden = false;
    const pad = parseFloat(getComputedStyle(src).paddingTop);
    hl.style.top = pad + (curLine - 1) * lineHeight() - src.scrollTop + "px";
  }

  function revealLine(line) {
    const top = (line - 1) * lineHeight();
    if (top < src.scrollTop + 20 || top > src.scrollTop + src.clientHeight - 40)
      src.scrollTop = Math.max(0, top - src.clientHeight / 3);
  }

  function gotoLine(line) {
    const lines = src.value.split("\n");
    let pos = 0;
    for (let i = 0; i < line - 1 && i < lines.length; i++) pos += lines[i].length + 1;
    src.focus();
    src.setSelectionRange(pos, pos + (lines[line - 1] || "").length);
    revealLine(line);
  }

  src.addEventListener("input", () => {
    if (state === "running") pause();
    if (src.value !== loadedSrc) {
      curLine = 0;
      if (state !== "idle") setStatus("edited, press run or step to assemble again", "dim");
    }
    gutter();
    save();
  });
  src.addEventListener("scroll", () => {
    gut.scrollTop = src.scrollTop;
    placeHighlight();
  });
  src.addEventListener("keydown", (e) => {
    if (e.key === "Tab" && !e.shiftKey && !e.ctrlKey && !e.metaKey) {
      // Tab inserts spaces up to the next 8-column stop, like an assembler file.
      e.preventDefault();
      const p = src.selectionStart;
      const col = p - src.value.lastIndexOf("\n", p - 1) - 1;
      document.execCommand("insertText", false, " ".repeat(8 - (col % 8)));
    } else if ((e.ctrlKey || e.metaKey) && e.key === "Enter") {
      e.preventDefault();
      run();
    } else if (e.key === "F10" || ((e.ctrlKey || e.metaKey) && e.key === "'")) {
      e.preventDefault();
      step();
    }
  });

  /* Machine view ---------------------------------------------------------- */

  function showRegs() {
    const r = vm.regs();
    const fmt = $("dec").checked ? (v) => String(v | 0).padStart(11) : (v) => hex(v);
    let h = "";
    for (let i = 0; i < 32; i++) {
      const name = ("x" + i).padEnd(4) + REGS[i].padEnd(5);
      h += `<span class="${changed.has(i) ? "hot" : i && r[i] ? "" : "dim"}">${name}${fmt(r[i])}</span>`;
    }
    $("regs").innerHTML = h;
    const pc = vm.pc();
    const mode = vm.priv() === 3 ? "machine" : "user";
    $("pcline").innerHTML =
      `pc <b>${hex(pc)}</b>  mode <b>${mode}</b>  instructions <b>${vm.instret().toLocaleString("en-US")}</b>`;
  }

  function showDis() {
    const pc = vm.pc();
    const L = vm.layout();
    const start = Math.max(0, pc - 4 * 6) & ~3;
    let h = "";
    for (let i = 0, a = start; i < 14 && a < L.text; i++, a += 4) {
      const s = vm.symAt(a);
      if (s) h += `<span class="lab">${esc(s)}:</span>\n`;
      const d = vm.dis(a, $("alias").checked);
      const cur = a === pc;
      const line = vm.lineOf(a);
      h += `<span class="${cur ? "cur" : d.ok ? "" : "dim"}" data-line="${line}">${cur ? "▸" : " "}${hex(a)}  ${hex(d.word)}  ${esc(d.text)}</span>\n`;
    }
    if (pc >= L.text) h += `<span class="cur">▸${hex(pc)}  (outside the program text)</span>\n`;
    $("dis").innerHTML = h;
  }

  /* 16 bytes a row when the pane is wide enough for the whole line, else 8. */
  function memBytesPerRow() {
    const m = $("mem");
    const cs = getComputedStyle(m);
    const charW = parseFloat(cs.fontSize) * 0.6;
    const avail = m.clientWidth - parseFloat(cs.paddingLeft) - parseFloat(cs.paddingRight);
    return !m.clientWidth || avail >= 76 * charW ? 16 : 8;
  }

  function showMem() {
    const L = vm.layout();
    const ram = vm.ram();
    const per = memBytesPerRow();
    const rows = per === 16 ? 8 : 12;
    let base = memAddr;
    if (base === null) base = L.dataSize || !L.bssSize ? L.data : L.bss;
    base = Math.max(0, Math.min(base & ~(per - 1), ram.length - rows * per));
    const [sa, sl] = vm.lastStore();
    const syms = vm.symbols().filter((s) => s.value >= L.data);
    let h = "";
    for (let row = 0; row < rows; row++) {
      const a = base + row * per;
      let hx = "", asc = "";
      for (let i = 0; i < per; i++) {
        const b = ram[a + i];
        const hot = sl && a + i >= sa && a + i < sa + sl;
        const t = b.toString(16).padStart(2, "0");
        hx += (hot ? `<span class="hot">${t}</span>` : b ? t : `<span class="dim">${t}</span>`) + (i === 7 && per === 16 ? "  " : " ");
        const c = b >= 32 && b < 127 ? esc(String.fromCharCode(b)) : ".";
        asc += hot ? `<span class="hot">${c}</span>` : c;
      }
      const lab = syms.find((s) => s.value >= a && s.value < a + per);
      h += `${hex(a)}  ${hx} ${asc}${lab ? `  <span class="lab">${esc(lab.name)}</span>` : ""}\n`;
    }
    $("mem").innerHTML = h;
    if (document.activeElement !== $("memaddr")) $("memaddr").value = hex(base);
  }

  function refresh() {
    if (!vm || state === "idle") return;
    showRegs();
    showDis();
    showMem();
    const line = vm.lineOf(vm.pc());
    curLine = src.value === loadedSrc ? line : 0;
    placeHighlight();
  }

  function flushOutput() {
    const s = vm.output();
    if (s) print(s);
  }

  /* Running --------------------------------------------------------------- */

  function assemble() {
    errors = vm.load(src.value, $("stdin").value.replace(/\\n/g, "\n"));
    loadedSrc = src.value;
    con.textContent = "";
    gutter();
    if (errors.length) {
      state = "idle";
      curLine = 0;
      placeHighlight();
      for (const e of errors) {
        const s = document.createElement("a");
        s.href = "#";
        s.className = "err";
        s.textContent = (e.line ? `line ${e.line}: ` : "") + e.msg + "\n";
        s.onclick = (ev) => {
          ev.preventDefault();
          if (e.line) gotoLine(e.line);
        };
        con.appendChild(s);
      }
      setStatus(`${errors.length} error${errors.length > 1 ? "s" : ""}`, "hot");
      $("regs").innerHTML = $("dis").innerHTML = $("mem").innerHTML = "";
      $("pcline").textContent = "";
      return false;
    }
    const L = vm.layout();
    print(`assembled: ${L.text} bytes of code, ${L.dataSize} of data, ${L.bssSize} of bss\n`, "sys");
    prevRegs = vm.regs();
    changed = new Set();
    memAddr = null;
    state = "ready";
    setStatus("ready at " + hex(vm.pc()), "");
    return true;
  }

  function ensureLoaded() {
    if (state === "idle" || state === "done" || src.value !== loadedSrc) return assemble();
    return true;
  }

  function finished(stop) {
    flushOutput();
    state = "done";
    stopTimer();
    const n = vm.instret().toLocaleString("en-US");
    if (stop === "exited") {
      const code = vm.exitCode();
      print(`\nexited with status ${code} after ${n} instructions\n`, code ? "hot" : "sys");
      setStatus(`exited (${code})`, code ? "hot" : "");
    } else if (stop === "fault") {
      print(`\n${vm.fault()}: no trap handler, stopped\n`, "hot");
      setStatus("fault", "hot");
      const l = vm.lineOf(vm.pc());
      if (l) revealLine(l);
    } else if (stop === "ebreak") {
      print(`\nebreak at ${hex(vm.pc() - 4)}: press step or run to continue\n`, "sys");
      setStatus("breakpoint", "");
      state = "paused";
    } else if (stop === "wfi") {
      print(`\nwfi: waiting for an interrupt that cannot come, stopped\n`, "sys");
      setStatus("wfi", "");
    }
    buttons();
  }

  function stopTimer() {
    if (timer) cancelAnimationFrame(timer);
    timer = 0;
  }

  function diffRegs() {
    const r = vm.regs();
    changed = new Set();
    for (let i = 0; i < 32; i++) if (r[i] !== prevRegs[i]) changed.add(i);
    prevRegs = r;
  }

  function step() {
    if (state === "running") pause();
    if (!ensureLoaded()) return;
    if (state === "done") return;
    const stop = vm.step();
    diffRegs();
    flushOutput();
    if (stop !== "running") finished(stop);
    else {
      state = "paused";
      setStatus("paused at " + hex(vm.pc()));
    }
    refresh();
    const l = vm.lineOf(vm.pc());
    if (l) revealLine(l);
    buttons();
  }

  function run() {
    if (state === "running") return pause();
    if (!ensureLoaded()) return;
    if (state === "done") {
      if (!assemble()) return;
    }
    state = "running";
    setStatus("running", "");
    buttons();
    const speed = +$("speed").value; // instructions per second, 0 = as fast as possible
    let budget = 0, last = performance.now();
    lastRunStart = last;
    lastRunCount = vm.instret();
    let chunk = 100000;
    const frame = (now) => {
      timer = 0;
      if (state !== "running") return;
      let stop;
      if (speed) {
        budget += ((now - last) / 1000) * speed;
        last = now;
        const n = Math.floor(budget);
        budget -= n;
        stop = "running";
        for (let i = 0; i < n && stop === "running"; i++) stop = vm.step();
        diffRegs();
      } else {
        // Run for about 12 ms per frame, so the page stays responsive.
        const t0 = performance.now();
        stop = vm.run(chunk);
        const dt = performance.now() - t0;
        if (dt < 6) chunk = Math.min(chunk * 2, 50000000);
        else if (dt > 16) chunk = Math.max(chunk >> 1, 1000);
        changed = new Set();
        prevRegs = vm.regs();
      }
      flushOutput();
      refresh();
      if (speed) {
        const l = vm.lineOf(vm.pc());
        if (l) revealLine(l);
      }
      const secs = (performance.now() - lastRunStart) / 1000;
      if (secs > 0.25 && !speed)
        $("mips").textContent = `${((vm.instret() - lastRunCount) / secs / 1e6).toFixed(0)} million instructions/s`;
      if (stop !== "running") finished(stop);
      else timer = requestAnimationFrame(frame);
    };
    timer = requestAnimationFrame(frame);
  }

  function pause() {
    stopTimer();
    if (state === "running") {
      state = "paused";
      flushOutput();
      setStatus("paused at " + hex(vm.pc()));
      refresh();
      const l = vm.lineOf(vm.pc());
      if (l) revealLine(l);
    }
    buttons();
  }

  function reset() {
    stopTimer();
    if (!assemble()) return;
    refresh();
    buttons();
  }

  function buttons() {
    $("run").textContent = state === "running" ? "pause" : state === "paused" ? "continue" : "run";
  }

  /* Examples, saving and sharing ------------------------------------------ */

  function save() {
    try {
      localStorage.setItem("incir.src", src.value);
    } catch (e) { /* private mode */ }
  }

  function b64url(s) {
    const b = enc.encode(s);
    let bin = "";
    for (let i = 0; i < b.length; i++) bin += String.fromCharCode(b[i]);
    return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  }

  function unb64url(s) {
    const bin = atob(s.replace(/-/g, "+").replace(/_/g, "/"));
    return new TextDecoder().decode(Uint8Array.from(bin, (c) => c.charCodeAt(0)));
  }

  function setSource(text, name) {
    stopTimer();
    src.value = text;
    src.scrollTop = 0;
    errors = [];
    state = "idle";
    loadedSrc = null;
    curLine = 0;
    con.textContent = "";
    $("regs").innerHTML = $("dis").innerHTML = $("mem").innerHTML = "";
    $("pcline").textContent = "";
    $("mips").textContent = "";
    $("note").textContent = name && NOTES[name] ? NOTES[name] + "." : "";
    setStatus("press run, or step through one instruction at a time", "dim");
    for (const b of $("ex").querySelectorAll("button")) b.setAttribute("aria-pressed", b.dataset.name === name);
    gutter();
    if (assemble()) {
      refresh();
      setStatus("press run, or step through one instruction at a time", "dim");
    }
    buttons();
    save();
  }

  function initPage() {
    for (const ex of EXAMPLES) {
      const b = document.createElement("button");
      b.type = "button";
      b.textContent = ex.name + ".s";
      b.dataset.name = ex.name;
      b.onclick = () => setSource(ex.src, ex.name);
      $("ex").appendChild(b);
    }
    $("run").onclick = run;
    $("step").onclick = step;
    $("reset").onclick = reset;
    $("dec").onchange = () => vm && state !== "idle" && showRegs();
    $("alias").onchange = () => vm && state !== "idle" && showDis();
    $("memaddr").addEventListener("change", () => {
      const v = $("memaddr").value.trim();
      if (!v) memAddr = null;
      else {
        const sym = vm && vm.symbols().find((s) => s.name === v);
        memAddr = sym ? sym.value : parseInt(v.replace(/^0x/i, ""), 16) || 0;
      }
      if (vm && state !== "idle") showMem();
    });
    $("dis").addEventListener("click", (e) => {
      const l = +(e.target.closest("[data-line]") || {}).dataset?.line;
      if (l) gotoLine(l);
    });
    $("share").onclick = async () => {
      const url = location.href.split("#")[0] + "#src=" + b64url(src.value);
      history.replaceState(null, "", url);
      try {
        await navigator.clipboard.writeText(url);
        $("share").textContent = "link copied";
      } catch (e) {
        $("share").textContent = "link is in the address bar";
      }
      setTimeout(() => ($("share").textContent = "share"), 2000);
    };
    window.addEventListener("resize", () => {
      placeHighlight();
      if (vm && state !== "idle") showMem();
    });

    let initial = null, name = null;
    const m = /#src=([\w-]+)/.exec(location.hash);
    if (m) {
      try {
        initial = unb64url(m[1]);
      } catch (e) { /* bad link */ }
    }
    if (initial === null) {
      try {
        initial = localStorage.getItem("incir.src");
      } catch (e) { /* private mode */ }
    }
    if (initial === null || !initial.trim()) {
      initial = EXAMPLES.length ? EXAMPLES[0].src : "";
      name = EXAMPLES.length ? EXAMPLES[0].name : null;
    } else {
      const ex = EXAMPLES.find((e) => e.src === initial);
      name = ex ? ex.name : null;
    }
    setSource(initial, name);
  }

  const b64 = "__INCIR_WASM_BASE64__";
  const bytes = Uint8Array.from(atob(b64), (c) => c.charCodeAt(0));
  load(bytes).then((v) => {
    vm = v;
    $("ver").textContent = "incir " + vm.version() + " (wasm32)";
    initPage();
  }).catch((e) => {
    setStatus("could not start WebAssembly: " + e.message, "hot");
  });
})(typeof globalThis !== "undefined" ? globalThis : this);
