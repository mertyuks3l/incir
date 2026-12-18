#include <stdio.h>
#include <stdlib.h>

#include "rt.h"

void put_char(char c) { putchar(c); }

void *rt_alloc(size_t n) {
    void *p = calloc(1, n);
    if (!p) abort();
    return p;
}

int test_main(void);
int main(void) { return test_main(); }
