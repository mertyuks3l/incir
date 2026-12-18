/* queens.c: counts the solutions of the N-queens puzzle for N = 1..9.
 *
 * examples/queens-clang.s is this file compiled by clang:
 *
 *   clang --target=riscv32 -march=rv32im -mabi=ilp32 -O2 -S -mno-relax \
 *         -fno-asynchronous-unwind-tables -o examples/queens-clang.s examples/queens.c
 *
 * incir assembles clang's output as it is, and since there is no _start,
 * adds one that calls main and exits with its return value. */

static void write_out(const char *buf, unsigned len) {
    register long a0 __asm__("a0") = 1;
    register long a1 __asm__("a1") = (long)buf;
    register long a2 __asm__("a2") = len;
    register long a7 __asm__("a7") = 64; /* write */
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
}

static int solve(int n, unsigned cols, unsigned d1, unsigned d2) {
    unsigned all = (1u << n) - 1;
    if (cols == all) return 1;
    int count = 0;
    for (unsigned free = all & ~(cols | d1 | d2); free;) {
        unsigned bit = free & -free;
        free -= bit;
        count += solve(n, cols | bit, (d1 | bit) << 1, (d2 | bit) >> 1);
    }
    return count;
}

int main(void) {
    char line[32];
    for (int n = 1; n <= 9; n++) {
        int s = solve(n, 0, 0, 0), i = 0;
        line[i++] = (char)('0' + n);
        for (const char *t = " queens: "; *t; t++) line[i++] = *t;
        char digits[8];
        int k = 0;
        do digits[k++] = (char)('0' + s % 10);
        while (s /= 10);
        while (k) line[i++] = digits[--k];
        line[i++] = '\n';
        write_out(line, (unsigned)i);
    }
    return 0;
}
