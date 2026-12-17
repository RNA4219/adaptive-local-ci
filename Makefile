CC ?= gcc
UNAME_S := $(shell uname -s 2>/dev/null || echo Windows)
STRIP_FLAG := -s
ifeq ($(UNAME_S),Darwin)
    STRIP_FLAG :=
endif
CFLAGS := -std=c11 -O3 $(STRIP_FLAG) -Wall -Wextra -Werror -Wformat=2 -Wshadow -Iinclude
SRCS := src/core_base.c \
        src/project_analyzer.c \
        src/change_detector.c \
        src/journal_and_cache.c \
        src/impact_and_selector.c \
        src/dag_and_scheduler.c \
        src/runner.c \
        src/cli_main.c

ifeq ($(OS),Windows_NT)
    BIN := bin/lci.exe
else
    BIN := bin/lci
    LDFLAGS += -lpthread -lm
endif

.PHONY: all test clean

all: $(BIN)

$(BIN): $(SRCS) include/lci.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRCS) -o $(BIN) $(LDFLAGS)

PYTHON ?= $(shell command -v python 2>/dev/null || command -v python3 2>/dev/null || echo python)

test: $(BIN)
	$(PYTHON) -B -m pytest tests -q -p no:cacheprovider

clean:
	rm -rf bin build
