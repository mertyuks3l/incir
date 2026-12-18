/* malloc and friends for the WebAssembly build (see web/incir_wasm.c). */
#ifndef INCIR_WASM_STDLIB_H
#define INCIR_WASM_STDLIB_H
#include <stddef.h>
void *malloc(size_t n);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t n);
void free(void *p);
#endif
