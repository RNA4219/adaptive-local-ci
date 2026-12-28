# Ultra-Lightweight Resource Budget & Lifecycle Accounting Specification (`RESOURCE_BUDGET.md`)

`adaptive-local-ci` (`lci`) treats lightweightness not merely as an aspirational slogan, but as an **enforced runtime subsystem and hard engineering gate**.

---

## 1. Initial Design Budgets (Section 6 Hard Gates)

| Metric | Target Budget | Measurement Protocol (Unified Baseline) | Gate Enforcement |
|---|---:|---|---|
| **Distribution Binary Size** | `<= 10 MB` | Single stripped standalone `.exe` / ELF / Mach-O binary (`objdump -p` / `ldd` verifying 0 non-OS runtime libraries). | Build & `lci doctor` / CI gate |
| **CLI Startup Time** | `<= 20 ms` | Wall-clock P50 over 25 cold/warm invocations of `lci --version` / `lci doctor --fast` on Windows x64 NVMe. | Automated benchmark suite |
| **Runner Standalone RAM** | `<= 10 MB` | `lci` supervisor process `PeakWorkingSetSize` (Win32 kernel `GetProcessMemoryInfo`, excluding child compiler/test process trees) during `--jobs 4` execution. | Win32 kernel counter gate |
| **Selector Normal RAM** | `<= 50 MB` | `lci plan` `PeakWorkingSetSize` on a 1,000-module / 10,000-file repository. | Win32 kernel counter gate |
| **No-Change Plan Generation** | `<= 50 ms` | Wall-clock P50 of `lci plan --json` on a clean working tree (warm derived project index). | Automated benchmark suite |
| **10,000-File Plan Generation** | `<= 500 ms` | Wall-clock P50 of `lci plan --json` on a 10,000-file / 1,000-module Git repository with working-tree edits. | Automated benchmark suite |
| **Engine Build Artifacts** | `<= 200 MB` | Total disk size of `lci`'s own build output + compiler intermediate directory even after 100 iterative rebuilds. | Language PoC & build gate |
| **Engine Dependency Cache** | `<= 500 MB` | Total external third-party library cache required to build `lci` (`0 MB` when zero external dependencies are used). | Language PoC & zero-dep rule |
| **Resident Daemons** | `0` | Process table check after `lci` exit (`0` background workers/servers left behind). | Integration test assertion |
| **Mandatory External Runtime / DB / LLM / Network** | `0` | Offline execution in clean `PATH` containing only OS + target project's own tools (`git`/compilers), zero SQL server, zero Node/Python/Docker, zero LLM API calls. | Airgapped integration test |

> **Governance Rule**: None of the budgets above may be relaxed silently for implementation convenience. Any deviation on extreme edge environments (e.g., external USB spinning HDD vs. NVMe SSD) must be explicitly measured, documented with physical IOPS cause, and separated by storage class.

---

## 2. Five-Category Resource Accounting Separation

`lci` strictly separates and reports five distinct resource categories in `lci cache stats --json`, `lci doctor --json`, and `lci benchmark --json` so engine overhead is never conflated with target project bloat:

| Category ID | Category Name | What It Includes | Ownership & GC Authority |
|---|---|---|---|
| **`CAT-1`** | **Engine Dev & Build Resources** | `lci`'s own source tree, compiler intermediates, and test binaries when building `lci` itself. | Managed by `lci` build script (`<= 200 MB` artifact cap, `0 MB` third-party dep cache). |
| **`CAT-2`** | **Engine Runtime Process Resources** | `lci` process RAM (`Runner <= 10 MB`, `Selector <= 50 MB`), CPU time, file descriptors, and bounded streaming log ring buffers (`16 KiB` per active child). | Enforced inside `lci` via arena/bounded buffers and streaming file sinks. |
| **`CAT-3`** | **Target Project Build & Test Runtime** | CPU, RAM, and wall time consumed by *child* processes spawned by `lci` (`gcc`, `cargo test`, `pytest`, `go test`, `tsc`, etc.). | Measured per child via OS job/process handles and recorded in `Journal` (`child_peak_ram_mb`, `child_cpu_ms`) to drive future `Resource-aware Scheduler` packing. |
| **`CAT-4`** | **Target Project Artifacts & Caches** | Files created by the target project (`target/`, `node_modules/`, `build/`, `.pytest_cache/`, `dist/`). | **Read-only observation & advisory warnings ONLY**. `lci` **NEVER deletes target project files or unknown files without explicit user configuration/command**; it reports bloat warnings (e.g., duplicate multi-worktree Rust `target/` > threshold) and recommends shared `CARGO_TARGET_DIR` policies. |
| **`CAT-5`** | **Engine Managed State (`.lci/`)** | `.lci/index/` (derived project graph), `.lci/journal/` (execution history segments & compacted rollup), `.lci/cache/` (verifying-trace metadata & optional artifact blobs), `.lci/runs/` (recent structured evidence & bounded failure logs). | **100% owned and strictly quota-enforced by `lci`** via automatic watermark compaction and `lci cache gc`. |

---

## 3. Bounded Storage Quotas & Multi-Run Asymptotic Stability (10 to 10,000 Runs)

To guarantee zero unbounded growth across **10, 100, 1,000, and 10,000+ consecutive runs**:

1. **Default `.lci/` Quotas** (configurable in `lci.toml` / `lci.json`):
   - `max_journal_mb = 16` (`16 MB` hard cap; auto-compacts raw segment files into fixed-size per-task ring-buffer summaries once uncompacted segments exceed `2 MB` or `128` runs).
   - `max_cache_mb = 64` (`64 MB` metadata + optional local blob cap; LRU + cost-benefit score `saved_ms / size_bytes` eviction down to `75%` low-watermark when `100%` high-watermark is reached).
   - `max_run_logs_mb = 16` (retains last `N = 32` structured run receipts & failure log tails; older run logs pruned automatically).
   - **Total default `.lci/` ceiling**: **`<= 96 MB`** regardless of whether `lci` is executed 10 times or 100,000 times!
2. **Low-Disk Fail-Safe Circuit Breaker**:
   - Before starting `lci run`, `Resource-aware Scheduler` queries OS volume free space (`GetDiskFreeSpaceExW` / `statvfs`).
   - If `free_disk_mb < min_free_disk_mb` (default `512 MB`), `lci` first runs non-destructive `.lci/` emergency GC; if free disk remains below threshold, `lci` **halts execution cleanly before spawning heavy build tasks**, sets Evidence Gate state `blocked` (`reason = "insufficient_disk_budget"`), and reports exact free vs. required MB.
3. **GC Overhead Accounting**:
   - Every `Journal Compaction` and `Cache GC` operation records `gc_wall_ms`, `gc_cpu_ms`, `bytes_reclaimed`, and `entries_evicted` so lifecycle maintenance overhead itself is audited (`target <= 15 ms` for routine incremental compaction).
