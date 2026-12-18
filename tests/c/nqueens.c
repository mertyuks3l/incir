/* Counts the solutions of the N-queens puzzle for N = 1..10 with bitmasks. */
#include "rt.h"

static int solve(int n, uint32_t cols, uint32_t d1, uint32_t d2) {
    uint32_t all = (1u << n) - 1;
    if (cols == all) return 1;
    int count = 0;
    uint32_t free = all & ~(cols | d1 | d2);
    while (free) {
        uint32_t bit = free & -free;
        free -= bit;
        count += solve(n, cols | bit, (d1 | bit) << 1, (d2 | bit) >> 1);
    }
    return count;
}

int test_main(void) {
    static const int known[] = {1, 0, 0, 2, 10, 4, 40, 92, 352, 724};
    int bad = 0;
    for (int n = 1; n <= 10; n++) {
        int s = solve(n, 0, 0, 0);
        put_int(n);
        put_str(" queens: ");
        put_int(s);
        put_char('\n');
        bad += s != known[n - 1];
    }
    return bad;
}
