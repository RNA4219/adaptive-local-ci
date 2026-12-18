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

PYTHON ?= $(shell if [ -x .venv/Scripts/python.exe ]; then echo .venv/Scripts/python.exe; elif [ -x .venv/bin/python ]; then echo .venv/bin/python; elif python -c "import sys" >/dev/null 2>&1; then command -v python; elif python3 -c "import sys" >/dev/null 2>&1; then command -v python3; elif py -3 -c "import sys" >/dev/null 2>&1; then echo "py -3"; else echo python; fi)

test: $(BIN)
	$(PYTHON) -B -m pytest tests -q -p no:cacheprovider

clean:
	rm -rf bin build
