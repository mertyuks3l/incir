/* Quicksort, merge sort and heap sort on the same pseudo-random data. */
#include "rt.h"

static uint32_t seed = 12345;
static uint32_t next(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void quicksort(int32_t *a, int lo, int hi) {
    while (lo < hi) {
        int32_t p = a[(lo + hi) / 2];
        int i = lo, j = hi;
        while (i <= j) {
            while (a[i] < p) i++;
            while (a[j] > p) j--;
            if (i <= j) {
                int32_t t = a[i];
                a[i++] = a[j];
                a[j--] = t;
            }
        }
        if (j - lo < hi - i) {
            quicksort(a, lo, j);
            lo = i;
        } else {
            quicksort(a, i, hi);
            hi = j;
        }
    }
}

static void mergesort(int32_t *a, int32_t *tmp, int n) {
    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = a[i] <= a[j] ? a[i++] : a[j++];
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi) tmp[k++] = a[j++];
        }
        for (int i = 0; i < n; i++) a[i] = tmp[i];
    }
}

static void sift(int32_t *a, int i, int n) {
    for (;;) {
        int m = i, l = 2 * i + 1, r = l + 1;
        if (l < n && a[l] > a[m]) m = l;
        if (r < n && a[r] > a[m]) m = r;
        if (m == i) return;
        int32_t t = a[i];
        a[i] = a[m];
        a[m] = t;
        i = m;
    }
}

static void heapsort(int32_t *a, int n) {
    for (int i = n / 2 - 1; i >= 0; i--) sift(a, i, n);
    for (int i = n - 1; i > 0; i--) {
        int32_t t = a[0];
        a[0] = a[i];
        a[i] = t;
        sift(a, 0, i);
    }
}

static uint32_t checksum(const int32_t *a, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (uint32_t)a[i]) * 16777619u;
    return h;
}

static int sorted(const int32_t *a, int n) {
    for (int i = 1; i < n; i++)
        if (a[i - 1] > a[i]) return 0;
    return 1;
}

int test_main(void) {
    enum { N = 5000 };
    int32_t *orig = rt_alloc(N * 4), *a = rt_alloc(N * 4), *tmp = rt_alloc(N * 4);
    for (int i = 0; i < N; i++) orig[i] = (int32_t)next() % 100000;
    int bad = 0;
    for (int alg = 0; alg < 3; alg++) {
        for (int i = 0; i < N; i++) a[i] = orig[i];
        if (alg == 0) quicksort(a, 0, N - 1);
        if (alg == 1) mergesort(a, tmp, N);
        if (alg == 2) heapsort(a, N);
        put_str(alg == 0 ? "quicksort " : alg == 1 ? "mergesort " : "heapsort  ");
        put_hex(checksum(a, N));
        put_str(sorted(a, N) ? " sorted\n" : " NOT sorted\n");
        bad += !sorted(a, N);
    }
    put_str("min ");
    put_int(a[0]);
    put_str(" max ");
    put_int(a[N - 1]);
    put_char('\n');
    return bad;
}
