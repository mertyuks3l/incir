#!/bin/sh
# Build the browser demo: incir's core compiled to WebAssembly with plain
# clang (no Emscripten, no WASI, no libc), inlined with the JavaScript and
# the example programs into one self-contained web/dist/index.html.
#
# Needs clang with the wasm32 target and wasm-ld (Debian/Ubuntu: clang, lld).
set -eu
cd "$(dirname "$0")/.."
CLANG=${CLANG:-clang}
mkdir -p web/dist
$CLANG --target=wasm32 -std=c11 -Os -ffreestanding -nostdlibinc -isystem web/libc \
    -fno-builtin -Wall -Wextra -Werror -nostdlib -Wl,--no-entry -Wl,--export-dynamic \
    -Wl,--strip-all -Wl,-z,stack-size=262144 \
    -o web/dist/incir.wasm \
    src/cpu.c src/asm.c src/disasm.c src/elf.c web/incir_wasm.c
python3 - <<'PY'
import base64, glob, json, os
page = open("web/index.html").read()
js = open("web/incir.js").read()
wasm = base64.b64encode(open("web/dist/incir.wasm", "rb").read()).decode()
order = ["hello", "fib", "primes", "sort", "factorial", "traps", "queens-clang"]
examples = []
for name in order:
    path = "examples/%s.s" % name
    if os.path.exists(path):
        examples.append({"name": name, "src": open(path).read()})
assert "/*INCIR_JS*/" in page and "/*INCIR_EXAMPLES*/[]" in page
assert "__INCIR_WASM_BASE64__" in js
page = page.replace("/*INCIR_EXAMPLES*/[]", json.dumps(examples).replace("</", "<\\/"))
page = page.replace("/*INCIR_JS*/", js.replace("__INCIR_WASM_BASE64__", wasm))
open("web/dist/index.html", "w").write(page)
PY
echo "built web/dist/index.html ($(wc -c < web/dist/index.html) bytes, wasm $(wc -c < web/dist/incir.wasm))"
