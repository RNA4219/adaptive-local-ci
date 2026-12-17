CC := gcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -pedantic -O2

.PHONY: all lint test-arith test-clamp test-gcd clean

all: lint test-arith test-clamp test-gcd

lint:
	$(CC) -std=c11 -fsyntax-only -Wall -Wextra -Werror -pedantic math_ops.c test_math.c

test-arith: math_ops.c math_ops.h test_math.c
	$(CC) $(CFLAGS) math_ops.c test_math.c -o test_arith.exe
	./test_arith.exe arith

test-clamp: math_ops.c math_ops.h test_math.c
	$(CC) $(CFLAGS) math_ops.c test_math.c -o test_clamp.exe
	./test_clamp.exe clamp

test-gcd: math_ops.c math_ops.h test_math.c
	$(CC) $(CFLAGS) math_ops.c test_math.c -o test_gcd.exe
	./test_gcd.exe gcd

clean:
	rm -f test_arith.exe test_clamp.exe test_gcd.exe
