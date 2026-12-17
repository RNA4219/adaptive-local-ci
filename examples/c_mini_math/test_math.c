#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "math_ops.h"

static void test_arith(void) {
    assert(math_add(2, 3) == 5);
    assert(math_add(-7, 4) == -3);
    assert(math_dot2(3, 4, 2, -1) == 2);
    printf("PASS: arith\n");
}

static void test_clamp(void) {
    assert(math_clamp(5, 0, 10) == 5);
    assert(math_clamp(-3, 0, 10) == 0);
    assert(math_clamp(42, 0, 10) == 10);
    assert(math_clamp(7, 10, 0) == 7);
    printf("PASS: clamp\n");
}

static void test_gcd(void) {
    assert(math_gcd(54, 24) == 6);
    assert(math_gcd(0, 15) == 15);
    assert(math_gcd(-36, 48) == 12);
    assert(math_gcd(17, 13) == 1);
    printf("PASS: gcd\n");
}

int main(int argc, char **argv) {
    if (argc < 2) {
        test_arith();
        test_clamp();
        test_gcd();
        return 0;
    }
    if (strcmp(argv[1], "arith") == 0) {
        test_arith();
        return 0;
    }
    if (strcmp(argv[1], "clamp") == 0) {
        test_clamp();
        return 0;
    }
    if (strcmp(argv[1], "gcd") == 0) {
        test_gcd();
        return 0;
    }
    fprintf(stderr, "Unknown suite: %s\n", argv[1]);
    return 2;
}
