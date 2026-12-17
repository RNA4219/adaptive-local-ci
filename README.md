# `adaptive-local-ci` (`lci`) — Ultra-Lightweight & Optimal Adaptive Verification Selection Local CI Engine

`adaptive-local-ci` (`lci`) is a **standalone, zero-daemon, zero-runtime-dependency, single-binary (`~301 KiB (< 320 KiB)`) ISO C11 local CI engine** designed to minimize integration risk and verification cost for both human developers and high-concurrency multi-worktree AI coding agents.

It treats two engineering requirements as co-equal North Stars:
1. **Ultra-Lightweight Local CI**: `<= 320 KiB` stripped binary (`<= 10 MB` budget), `~10 ms` CLI startup (`<= 20 ms` budget), `~5–9.7 MB` supervisor RAM (`Runner <= 10 MB`, `Selector <= 50 MB` budgets), `0` background daemons, `0` external databases, `0` mandatory runtime LLMs, and strictly quota-bounded `.lci/` storage across 10,000+ runs.
2. **Optimal Adaptive Verification Selection**: Combines Scion-inspired $O(|\Delta|)$ delta discovery (`.git/index` binary fastpath + FIPS SHA-256 content verification), 3-tier confidence Safe-RTS dependency closure (`known` / `estimated` / `unknown` conservative escalation), 12-component Verifying-Trace caching, and Anthropic TIA-inspired `Listener` $\to$ `Journal` $\to$ `Selector` failure-density scheduling (`Smith's ratio` earliest-failure ordering) with an honest 9-state **Evidence Gate**.

---

## 1. Quick Start & Build

### Build From Source (Zero External Libraries)
Requires only a standard C11 compiler (`gcc`, `clang`, or `zig cc`):

```bash
# Using Make (Linux / macOS / Windows w64devkit)
make

# Or using the cross-platform zero-bloat build helper
python scripts/build.py
```

### Core CLI Workflow
```bash
# 1. Inspect project structure, languages, workspace modules, and active Git delta
lci inspect

# 2. Initialize deterministic lci.json configuration (add --trust to authorize local task commands)
lci init --trust

# 3. Verify engine health, host CPU/RAM/Disk budgets, and .lci/ integrity
lci doctor

# 4. Plan Only Mode (0 project commands executed): inspect selected vs omitted tasks & 8-field audit trail
lci plan --adaptive
lci plan --adaptive --json

# 5. Execute verifications by mode
lci run --fast        # Inner-loop direct Tier-0/1 feedback (stamps fast_partial_only if Tier-2 deferred)
lci run --adaptive    # Default: Safe-RTS + Verifying-Trace Cache + Journal TTFF Priority + Evidence Gate
lci run --full        # Execute all host-supported checks (baseline / periodic regression sweep)
lci run --audit       # Disable cache & audit Adaptive selection against Full execution

# 6. Explain selection/omission causality, inspect DAG, query Journal history, and manage Cache/GC
lci explain
lci graph --format dot
lci history --flaky-only
lci cache stats
lci cache verify --repair
lci cache gc --max-cache-mb 64
lci benchmark --lifecycle-runs 10000 --json
```

---

## 2. Eleven Logical Components in One Single Binary

| # | Component | Source Module | Responsibility |
|---:|---|---|---|
| 1 | **Project Analyzer** | `src/project_analyzer.c` | Deterministic manifest & workspace discovery (`C/C++/CMake/Make`, `Go`, `Rust/Cargo`, `Zig`, `Python/pytest/uv`, `TS/JS/npm/pnpm`, `.NET`, `JVM`, polyglot monorepos) with cached manifest digests. |
| 2 | **Change Detector** | `src/change_detector.c` | Native `.git/index` (`DIRC` v2/v3) reader + `git diff` range/rename support + SHA-256 content verification (never `mtime`-only); distinguishes `staged`/`unstaged`/`untracked`/`merge_base` drift. |
| 3 | **Impact Analyzer** | `src/impact_and_selector.c` | Combines manifest deps, local `#include`/`import` edges, and observed history with explicit `known`/`estimated`/`unknown` confidence and conservative connected-component escalation. |
| 4 | **Selector** | `src/impact_and_selector.c` | Self-lightweight small-project short-circuit, 9 selectable strategies, unconditional new/modified test bypass, and Smith-ratio earliest-failure priority scoring. |
| 5 | **DAG Planner** | `src/dag_and_scheduler.c` | Deduplication, cycle rejection (exit `3`), Kahn priority queue, and bottom-level critical path calculation. |
| 6 | **Resource-aware Scheduler** | `src/dag_and_scheduler.c` | Host CPU/RAM admission control (coexisting with IDEs and local LLM inference), `min_free_disk_mb` circuit breaker, and `exclusive_resource` mutexes. |
| 7 | **Runner** | `src/runner.c` | Hard `Plan Only` / untrusted-repo block; Win32 Job Objects / POSIX process-group tree termination on timeout; `16 KiB` bounded log ring buffers; pre/post-run SHA-256 TOCTOU source drift invalidation. |
| 8 | **Listener** | `src/journal_and_cache.c` | Stateless end-of-run atomic `.jseg` segment writer (CRC32-sealed, zero lock contention across concurrent `git worktree` AI agents). |
| 9 | **Journal** | `src/journal_and_cache.c` | Lazy on-read rollup (`rollup.snap`), event deduplication, `max_journal_mb` auto-compaction, commit-drift staleness warning, and *DeFlaker* same-hash flip detection. |
| 10 | **Cache** | `src/journal_and_cache.c` | 12-component SHA-256 Verifying-Trace receipts (`.vrc`, secret env vars redacted), separated from native build caches (zero `.cargo`/`node_modules` duplication), with cost-weighted LRU GC. |
| 11 | **Evidence Gate** | `src/cli_main.c` | 9 canonical states (`passed`, `cached`, `skipped`, `failed`, `timed_out`, `cancelled`, `blocked`, `unsupported`, `unknown`), 8-field omission audit records, and explicit non-guarantees. |

---

## 3. Specification & Documentation Index

- [ARCHITECTURE.md](ARCHITECTURE.md) — 11-module single-binary architecture & multi-worktree concurrency topology
- [LANGUAGE_SELECTION.md](LANGUAGE_SELECTION.md) — Empirical 7-language / 8-configuration PoC lifecycle benchmark & Multi-Criteria Decision Analysis (MCDA) report
- [DESIGN_DECISIONS.md](DESIGN_DECISIONS.md) — Architectural Decision Records (`ADR-001`..`ADR-006`)
- [REFERENCES.md](REFERENCES.md) — Primary source synthesis (Anthropic TIA, Anthropic Scion, Meltype, 26 comparative systems, RTS/PTS/CAS literature) & zero-runtime-coupling boundary
- [OPTIMIZATION_MODEL.md](OPTIMIZATION_MODEL.md) — Constrained multi-objective formulation, self-lightweight short-circuit inequality, and optimality vs. approximation classes
- [RESOURCE_BUDGET.md](RESOURCE_BUDGET.md) — Resource budgets, 5-category accounting (`CAT-1..5`), and 10,000-run lifecycle bounds
- [GUARANTEE_BOUNDARIES.md](GUARANTEE_BOUNDARIES.md) — 9-state Evidence Gate taxonomy, TOCTOU source-drift invalidation, and explicit non-guarantees
- [INTERFACE_CONTRACTS.md](INTERFACE_CONTRACTS.md) — 10 top-level CLI commands (15 mode-expanded operations + `--version`), exit codes `0..5`, `lci.json` config schema, and `lci.report.v1` JSON contract
- [CACHE_POLICY.md](CACHE_POLICY.md) — 12-component Verifying-Trace Cache, secret protection, and cost-weighted LRU GC
- [JOURNAL_POLICY.md](JOURNAL_POLICY.md) — Segment-WAL + lazy rollup Journal, staleness detection, and flaky test governance
- [BENCHMARK_RESULTS.md](BENCHMARK_RESULTS.md) — Resource budget, selection ablation, 10,000-run stability, and 10,000-run bounded storage evaluation
- [LIMITATIONS.md](LIMITATIONS.md) — Theoretical static-analysis bounds, OS enforcement asymmetries, and suite-oracle ceilings
- [ROADMAP.md](ROADMAP.md) — Future dynamic syscall tracing, speculative multi-agent merge-tree verification, and signed VRC federation
