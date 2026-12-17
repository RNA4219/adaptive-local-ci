CC := gcc
CFLAGS := -std=c11 -Iinclude -Wall -Wextra -Werror -pedantic -O2

.PHONY: lint build test clean

lint:
	$(CC) -std=c11 -Iinclude -fsyntax-only -Wall -Wextra -Werror -pedantic src/codec.c src/cli.c tests/test_codec.c

build: src/codec.c src/cli.c include/codec.h
	$(CC) $(CFLAGS) src/codec.c src/cli.c -o codec_cli.exe

test: src/codec.c tests/test_codec.c include/codec.h
	$(CC) $(CFLAGS) src/codec.c tests/test_codec.c -o test_codec.exe
	./test_codec.exe

clean:
	rm -f codec_cli.exe test_codec.exe
