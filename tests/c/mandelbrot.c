/* An ASCII Mandelbrot set in 16.16 fixed point (no floating point on RV32IM). */
#include "rt.h"

int test_main(void) {
    const int32_t one = 1 << 16;
    for (int y = 0; y < 24; y++) {
        for (int x = 0; x < 72; x++) {
            int32_t cr = -2 * one + x * (3 * one / 72);
            int32_t ci = -one + y * (2 * one / 24);
            int32_t zr = 0, zi = 0;
            int i = 0;
            while (i < 64) {
                int64_t zr2 = (int64_t)zr * zr >> 16, zi2 = (int64_t)zi * zi >> 16;
                if (zr2 + zi2 > 4 * (int64_t)one) break;
                int32_t t = (int32_t)(zr2 - zi2) + cr;
                zi = (int32_t)(((int64_t)zr * zi >> 15)) + ci;
                zr = t;
                i++;
            }
            put_char(" .:-=+*#%@"[i == 64 ? 9 : i % 9]);
        }
        put_char('\n');
    }
    return 0;
}
