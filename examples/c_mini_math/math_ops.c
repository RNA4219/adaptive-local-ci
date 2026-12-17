#include "math_ops.h"

int math_add(int a, int b) {
    return a + b;
}

int math_clamp(int val, int lo, int hi) {
    if (lo > hi) {
        int tmp = lo;
        lo = hi;
        hi = tmp;
    }
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

int math_gcd(int a, int b) {
    if (a < 0) a = -a;
    if (b < 0) b = -b;
    while (b != 0) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}

int math_dot2(int x1, int y1, int x2, int y2) {
    return (x1 * x2) + (y1 * y2);
}
