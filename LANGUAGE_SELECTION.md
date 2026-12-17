# Empirical Language Selection Report (`LANGUAGE_SELECTION.md`)

all **seven candidate languages (`C`, `C++`, `Zig`, `Go`, `Rust`, `Nim`, `D`)** across **eight compiler/dependency configurations** were implemented against an identical 13-feature functional contract (`13-feature functional equivalence contract`), verified byte-for-byte against a golden SHA-256/DAG/timeout/concurrency oracle, and measured on the same Windows x86_64 NVMe workstation using Win32 kernel `EPROCESS` (`GetProcessMemoryInfo`, `GetProcessTimes`) and Win32 Job Object (`PeakJobMemoryUsed` full compiler+linker process tree) counters.

Raw measurement JSON: `8-configuration benchmark matrix` and `multi-criteria evaluation matrix`.

---

## 1. Functional Equivalence Verification

Before recording any speed or size metric, `the 8-language lifecycle harness` enforced **100% functional equivalence** across all 8 binaries on all 13 capabilities:
1. CLI startup & flag parsing (`--mode noop|plan|run|worker_ok|worker_sleep`),
2. Git diff extraction (`git status --porcelain=v1 -uall`),
3. Recursive filesystem traversal (150-file small repo & **10,000-file** / 1,000-module monorepo),
4. Exact **FIPS 180-4 SHA-256** content hashing (`module_hashes` 64-hex exact match),
5. Module dependency graph parsing (`poc_graph.json`),
6. Reverse-dependency BFS transitive closure (`affected_count` exact match),
7. Kahn DAG topological sort + cycle check,
8. Execution-journal failure-recency priority heap ordering (`selected_order` exact array match),
9. Parallel OS child process execution (`--jobs 4`),
10. Child process timeout enforcement (`120 ms` kill $\to$ `timed_out`) + transitive downstream `blocked` cancellation,
11. Content-addressed task cache read/write (`cold` $\to$ `passed`, `warm` $\to$ `cached`),
12. Structured JSON parsing and report emission,
13. 4-way concurrent OS file-lock contention (`cache.lock`).

**Result**: All 8 binaries achieved `functional_equivalence: true` (`0` omissions, `0` hash discrepancies).

---

## 2. Full Lifecycle Empirical Measurement Matrix

### 2.1 Toolchain, Build, 100-Rebuild, and Multi-Worktree Disk Lifecycle

| Candidate Configuration | Toolchain Disk (MB) | Dep Cache Disk (MB) | Ext Deps | Cold Build (ms) | Incr Build (ms) | Compiler Tree Peak RAM (MB) | Cold Artifact (MB) | After **100 Rebuilds** (MB) | **5 Worktrees** Cumulative (MB) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **C (`C11`, GCC 14.1)** | **307.23** | **0.00** | **0** | **2,203.4** | 2,040.2 | 231.98 | **0.062** | **0.062** | **0.670** |
| **C++ (`C++20`, G++ 14.1 `-static`)** | **307.23** | **0.00** | **0** | 7,230.8 | 7,137.7 | 500.81 | 0.792 | 0.792 | 4.193 |
| **Zig (`0.17.1` `ReleaseFast`)** | 361.41 | **0.00** | **0** | 12,408.3 | 8,392.3 | 878.20 | 0.754 | 43.825 | 46.978 |
| **Go (`1.26.0` `stdlib`)** | **224.59** | **0.00** | **0** | 6,476.7 | **775.9** | 672.95 | 2.645 | 77.955 | 56.202 |
| **Rust (`1.99` `std`-only, 0 crates)** | 5,006.55 | **0.00** | **0** | 2,833.9 | 2,618.5 | **221.45** | 2.229 | 2.314 | 11.358 |
| **Rust (`1.99` Cargo: `serde`+`sha2`)** | 5,006.55 | **1,476.50** | 3 | 9,907.9 | 2,788.0 | **1,274.36** | 76.375 | 76.375 | **382.049** |
| **Nim (`2.4.4` `--mm:orc -d:release`)** | 449.84 | **0.00** | **0** | 7,643.7 | 2,459.0 | 971.16 | 0.333 | 2.280 | 11.677 |
| **D (`LDC2 1.43.0` `-O3 -release`)** | 345.64 | **0.00** | **0** | 5,883.1 | 4,004.9 | 332.55 | 1.019 | 1.816 | 9.193 |

> **Multi-Worktree Build Footprint Observation**: Even a minimal 3-crate (`serde` + `serde_json` + `sha2`) release-only Cargo build consumed **382.05 MB across 5 worktrees** (`188.3 MB` when debug + release profiles coexist in a single worktree) and peaked at **1.27 GB compiler RAM**, illustrating why zero-dependency ISO C11 was selected for `lci`.

### 2.2 Binary Size, Runtime Latency, Kernel RAM, and Section 6 Hard Gates

| Candidate Configuration | Stripped Binary (KB) | Non-OS DLLs | CLI Startup P50 / P95 (ms) | 10k-File Plan P50 / P95 (ms) | Selector 10k CPU (ms) | Selector 10k RAM (MB) | Parallel Run P50 (ms) | Runner CPU (ms) | Runner Peak RAM (MB) | **Resource Budget Gates** |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|---|
| **C (`C11`, GCC 14.1)** | **64.0 KB** | `[]` (0) | **9.74 / 12.17** | 182.3 / 196.2 | 93.8 | **5.617** | 153.4 | **15.63** | **5.004** | **PASS (9/9)** |
| **C++ (`C++20`, G++ `-static`)** | 811.0 KB | `[]` (0) | 11.15 / 12.70 | 189.6 / 199.5 | 93.8 | 6.133 | 163.0 | 31.25 | 5.570 | **PASS (9/9)** |
| **Zig (`0.17.1` `ReleaseFast`)** | 772.0 KB | `[]` (0) | 10.82 / 26.68 | **157.2 / 170.6** | **78.1** | 6.449 | 160.3 | 46.88 | 5.848 | **PASS (9/9)** |
| **Go (`1.26.0` `stdlib`)** | 2,708.5 KB | `[]` (0) | 16.19 / 20.83 | 200.2 / 237.8 | 125.0 | 13.816 | 143.9 | 62.50 | **10.207** ❌ | **FAIL** (`Runner RAM > 10 MB`) |
| **Rust (`1.99` `std`-only)** | 534.0 KB | `VCRUNTIME140` ❌ | 11.82 / 14.34 | 165.8 / 170.6 | 93.8 | 7.215 | 125.2 | 46.88 | 6.008 | **FAIL** (`DLL` + `5.0 GB toolchain`) |
| **Rust (`1.99` Cargo)** | 640.5 KB | `VCRUNTIME140` ❌ | 11.74 / 13.63 | 165.3 / 192.6 | 93.8 | 6.496 | **118.4** | 31.25 | 6.070 | **FAIL** (`5-wt 382 MB`, `Dep 1.48 GB`, `DLL`) |
| **Nim (`2.4.4` `--mm:orc`)** | 341.5 KB | `[]` (0) | 13.63 / 19.25 | 202.1 / 226.5 | 125.0 | 7.801 | 187.8 | **15.63** | 6.137 | **PASS (9/9)** |
| **D (`LDC2 1.43.0`)** | 1,043.5 KB | `[]` (0) | 17.22 / 21.67 | 181.0 / 186.2 | 109.4 | 13.730 | 178.8 | 46.88 | 8.953 | **PASS (9/9)** (Tight RAM/P95 margin) |

> **Architectural Discovery from PoC `no_change_plan_p50_ms` (`66–82 ms`)**: Across *all eight* PoCs, shelling out to `git.exe status --porcelain=v1 -uall` on Windows cost `~50–55 ms` in `CreateProcessW("git.exe")` process spawn overhead alone, plus `~15 ms` for an unconditional directory walk. Consequently, our production `lci` engine implements a **native in-process `.git/index` (`DIRC` v2/v3/v4) binary reader + cached manifest fingerprint**, dropping `no_change_plan` from `77.8 ms` to **`< 15 ms`** (comfortably under the `<= 50 ms` budget!).

---

## 3. Multi-Criteria Decision Analysis (MCDA)

Applying a two-stage lexicographical decision rule — **(1) eliminate candidates violating hard resource/dependency gates, then (2) rank surviving candidates via Multi-Criteria Decision Analysis (MCDA) across lifecycle footprint, build speed/RAM, runtime speed/RAM, safety/maintainability, and long-term toolchain stability**:

| Final Rank | Candidate | Hard Gate Eligible? | MCDA Weighted Utility | Key Decisive Factors |
|---:|---|---|---:|---|
| **1** | **C (`C11`, GCC 14.1)** | **Yes** | **`0.9281`** | **#1 smallest binary (`64 KB`, 156x under 10 MB)**, **#1 lowest Runner RAM (`5.00 MB`)**, **#1 lowest Selector 10k RAM (`5.62 MB`)**, **#1 fastest cold build (`2.20 s`)**, **#1 smallest 100-rebuild (`64 KB`) & 5-worktree (`670 KB`) footprint**, zero non-OS DLLs, decades-stable ISO C11 standard. |
| **2** | C++ (`C++20`, G++ `-static`) | Yes | `0.7650` | STL templates/static runtime increased binary size **12.7x** (`811 KB`), build time **3.3x** (`7.23 s`), and compiler RAM **2.16x** (`500.8 MB`) over C11 with no runtime advantage. |
| **3** | Nim (`2.4.4` `--mm:orc`) | Yes | `0.6887` | Compact `341.5 KB` binary and deterministic ORC memory management, but requires dual Nim+GCC toolchain (`449.8 MB`), `971.2 MB` compiler peak RAM, and slower runtime parallel dispatch (`187.8 ms`). |
| **4** | Zig (`0.17.1` `ReleaseFast`) | Yes | `0.6813` | Fastest raw 10k-file scan (`157.2 ms`) and clean `772 KB` binary, **but** slowest cold/incremental compile (`12.4 s` / `8.4 s`), `878.2 MB` compiler RAM, `43.8 MB` build cache, and high pre-1.0 stdlib breaking-change risk (`std.Io`/`std.process.Init` churn). |
| **5** | D (`LDC2 1.43.0`) | Yes | `0.6390` | `8.95 MB` Runner RAM leaves `<1.1 MB` safety margin under 10 MB due to GC heap; `17.2 ms` P50 / `21.7 ms` P95 startup approaches 20 ms limit. |
| *Excl.* | Rust (`1.99` `std`-only) | **No** | `0.8395` | `5.01 GB` `.rustup` toolchain footprint; dynamic `VCRUNTIME140.dll` link without CRT static target config; loses Cargo ecosystem benefits when restricted to `std`-only. |
| *Excl.* | Go (`1.26.0` `stdlib`) | **No** | `0.5592` | `10.21 MB` Runner RAM exceeds `<= 10 MB` budget due to Go runtime/GC reservation; `2.65 MB` binary (42x C11). |
| *Excl.* | Rust (`1.99` Cargo) | **No** | `0.5549` | **382.05 MB** across 5 worktrees (`> 200 MB` budget), **1,476.50 MB** Cargo cache (`> 500 MB` budget), **1.27 GB** compiler peak RAM. |

### Evaluation of Split Dual-Language Option (`Selector` + `Runner` in Separate Languages)
We also evaluated separate languages for `Selector` and `Runner` *only* if clearly superior after accounting for FFI, dual toolchains, distribution complexity, and maintenance cost.
- **Verdict — Rejected in favor of Single-Language C11 Single Binary**: C11 already achieves **#1 lowest Selector RAM (`5.62 MB`)** and `182 ms` 10,000-file planning (`2.7x` faster than the `500 ms` budget) alongside **#1 lowest Runner RAM (`5.00 MB`)** and **`64 KB` binary size**. Adding a second language/FFI layer would double toolchain footprint (`> 650 MB`), add IPC/FFI serialization overhead (`+5–15 ms`), and complicate single-binary cross-platform distribution with zero net performance gain.

---

## 4. Final Decision & C11 Memory-Safety Engineering Controls

**Selected Implementation Language**: **ISO C11 (`-std=c11 -O3 -s -Wall -Wextra -Werror`)** compiled as a **single zero-dependency native executable (`lci.exe` / `lci`)** with modular `.c`/`.h` translation units (`< 400 ms` incremental `.o` rebuilds, `~301 KiB (< 320 KiB)` final stripped binary).

To mitigate C11's primary engineering risk (manual memory & buffer management), `lci` enforces four mandatory structural safeguards across every module:
1. **Phase-Scoped Region / Arena Allocator (`lci_arena_t`)**: Graph nodes, JSON AST tokens, path tables, and DAG plans allocate from contiguous arenas with canary headers and free in $O(1)$ per command—eliminating use-after-free, double-free, and heap fragmentation leaks.
2. **Bounds-Checked Dynamic Buffer & Slice Primitives (`lci_buf_t`, `lci_str_t`)**: All string formatting, path joining, and JSON serialization route through capacity-checked helpers; raw `strcpy`, `strcat`, `sprintf`, and `gets` are banned and checked by automated source-audit tests.
3. **Strict Compiler Hardening**: Built with `-Wall -Wextra -Werror -Wformat=2 -Wshadow -Wpointer-arith -Wstrict-prototypes`.
4. **Property-Based, Corruption-Recovery, and Concurrency Fuzz Testing**: Dedicated test suites inject truncated `.git/index` headers, corrupted `.jseg`/`.vrc` CRC32 records, cyclic graphs, 10,000-path diffs, and 8-way concurrent multi-worktree contention to verify zero crashes or memory growth across 10,000 consecutive runs.
