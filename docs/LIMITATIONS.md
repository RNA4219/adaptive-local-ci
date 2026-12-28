# Epistemic Boundaries, Unsupported Domains, and Known Limitations (`LIMITATIONS.md`)

`adaptive-local-ci` (`lci`) documents its exact architectural, theoretical, and operational limitations openly rather than overclaiming completeness or soundness.

---

## 1. Fundamental Theoretical & Static Analysis Limits

1. **Undecidability of Arbitrary Dynamic Dependencies (Rice's Theorem & Reflection Bound)**:
   - Static import/include/workspace scanners cannot statically resolve string-constructed reflection (`Class.forName`, `getattr`, `dlopen`/`LoadLibraryW`), runtime environment-driven plugin discovery, IPC/HTTP calls to localhost services, or filesystem paths constructed dynamically at runtime.
   - **Mitigation & Residual Risk**: `lci` classifies modules using reflective/dynamic patterns as `dep_confidence = "estimated"` or `"unknown"`, automatically widening selection conservatively, and allows explicit `extra_inputs` / `deps` declarations in `lci.json`. However, undeclared out-of-tree side channels in user tests can still cause an unsound skip or stale cache hit if the author declares `cache_policy = "hermetic_deterministic"` falsely.
2. **No Kernel-Level Filesystem/Network Sandboxing in Default User-Space Execution**:
   - Unlike Linux-only `CLONE_NEWNS`/`CLONE_NEWNET` hermetic sandboxes (Bazel/Nix on Linux), `lci` runs directly as an unprivileged user-space supervisor across Windows, Linux, and macOS with zero daemon or container requirement.
   - Consequently, `lci`'s Verifying-Trace `Cache` verifies all *declared and analyzed* inputs, toolchains, lockfiles, and env vars, **not** undeclared ambient network calls or reads from `/tmp` / `%APPDATA%`. Tasks touching external state MUST be tagged `non_deterministic_or_external`.
3. **Insufficiency of Project Test Suites (`Full` Mode Oracle Ceiling)**:
   - Even `lci run --full` can only detect defects covered by the repository's configured checks (Goodenough–Gerhart theorem). If a repository lacks tests for a mutated requirement, both `--adaptive` and `--full` will report `passed` on configured tasks while leaving the unverified requirement uncovered.
4. **NP-Hardness of Resource-Constrained Precedence Scheduling**:
   - For general parallel DAGs ($|\mathcal{V}_{\text{exec}}| > 12$) with heterogeneous RAM/CPU/mutex constraints, `lci`'s Critical-Path + Smith-Ratio List Scheduler produces a **constraint-preserving feasible approximate schedule** (`optimality_class = "feasible_priority_approximation"`), not a mathematically proven global optimum.

---

## 2. OS-Specific Resource Enforcement Asymmetries

`lci` explicitly separates **hard OS-enforced limits** from **cooperative observation-based scheduling**:

| Control Dimension | Hard OS Enforcement Provided by `lci` | Cooperative / Observation-Only Boundary |
|---|---|---|
| **Wall-Clock Timeout & Process Tree Kill** | **Hard-enforced**: Win32 Job Objects (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` + `TerminateJobObject`) and POSIX process groups (`setpgid` + `kill(-pgid, SIGKILL)`) guarantee orphan-free termination of grandchild compiler/test processes. | None (Hard-enforced on Windows & POSIX). |
| **Concurrency (`--jobs`) & Exclusive Mutexes** | **Hard-enforced**: In-process semaphore + cross-worktree shared slot tokens limit active child processes and serialize `exclusive_resource` tasks. | Child tools that internally spawn unbounded worker threads (e.g., unconfigured Gradle/Cargo) should also receive `CARGO_BUILD_JOBS` / `GOMAXPROCS` hints injected by `lci`. |
| **RAM Budget (`max_ram_mb`)** | **Admission-gated + Observed**: `Scheduler` measures free host RAM (`GlobalMemoryStatusEx` / `/proc/meminfo`) and delays launching high-`est_ram_mb` tasks when budget is saturated; tracks child `PeakWorkingSetSize`. | Default mode does **not** set hard OS `JOB_OBJECT_LIMIT_JOB_MEMORY` OOM-kill caps unless `--hard-ram-kill` is requested, because mid-link OOM kills can leave external compiler build directories (`CMake`/`Cargo`) half-written. |
| **Disk Space & I/O** | **Hard pre-flight circuit breaker** (`min_free_disk_mb`) + hard `.lci/` cache/journal byte quotas (`max_cache_mb`, `max_journal_mb`). | `lci` cannot cap how many gigabytes an external tool (`cargo build`) writes into its own `target/` mid-command, and never deletes target-project files without user consent. |

---

## 3. Local vs. Remote & Multi-Branch Integration Limits

1. **Cross-Platform Matrix Gaps**: Tasks targeting an OS/architecture different from the local workstation are marked `unsupported` (never `passed`) and require remote CI or cross-target toolchains.
2. **Concurrent Branch Semantic Conflicts**: Passing `lci run --adaptive` inside two separate AI agent `git worktree` branches (`wt-A` and `wt-B`) does **not** guarantee their merged tree $M \oplus \Delta_A \oplus \Delta_B$ passes. `lci` detects `merge_base` advancement and requires post-merge / merge-queue re-verification before release.
3. **Initial Adapter Coverage**: Built-in deterministic adapters cover `C/C++ (CMake/Makefile)`, `Go`, `Rust (Cargo)`, `Zig`, `Python (pytest/uv/pyproject.toml)`, and `TypeScript/JavaScript (package.json/npm/pnpm)` plus polyglot monorepos. Projects using bespoke build DSLs require declarative `lci.json` task definitions rather than heuristic command guessing.
