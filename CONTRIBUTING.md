# Contributing to `adaptive-local-ci` (`lci`)

## Prerequisites

- **C11 Compiler**: `gcc` (11+), `clang` (14+), or `zig cc` (`0` third-party C libraries required).
- **Python 3.10+** with `pytest` and `jsonschema` (used only for the build helper, regression tests, and benchmarks; `lci` itself has zero runtime dependencies).
- **Git 2.30+** for Git delta and multi-worktree integration tests.

## Building

```bash
# Cross-platform build helper (Linux, macOS, Windows)
python scripts/build.py

# Or using Make
make
```

All C11 translation units must compile cleanly with `0` warnings under `-std=c11 -O3 -s -Wall -Wextra -Werror -Wformat=2 -Wshadow`.

## Running Tests

```bash
pytest -q
```

## Running Standalone Benchmarks

```bash
python benchmarks/benchmark_runner.py --out benchmarks/results/latest.json
python benchmarks/render_benchmark_report.py --input benchmarks/results/latest.json --out docs/BENCHMARK_RESULTS.md
```

## Engineering Invariants

1. **Zero Mandatory Daemons or Runtime Services**: Do not introduce background daemons, external databases, containers, or runtime LLM calls.
2. **Memory & Bounds Safety**: Route allocations through `lci_arena_t` and dynamic formatting through `lci_buf_t`. Unsafe C string functions (`strcpy`, `strcat`, `sprintf`, `gets`) are forbidden and checked by `tests/test_unit_and_cli.py`.
3. **Soundness Before Omission**: Never rely solely on file `mtime` to skip lockfile or config hashing, never mask failing or flaky tests as `passed`, and always preserve the 8-field omission audit contract in `lci.report.v1`.
