# System Architecture Specification (`ARCHITECTURE.md`)

`adaptive-local-ci` (`lci`) is a **zero-daemon, zero-external-dependency, `~301 KiB (< 320 KiB)` single-binary ISO C11 local CI and adaptive verification selection engine** designed for both human developers and high-concurrency multi-worktree AI coding agents.

---

## 1. Logical Architecture Inside Single Native Binary

`lci` separates 11 logical components across 8 cohesive C11 translation units compiled into one standalone executable:

```mermaid
flowchart TB
    CLI["CLI & Output Surface (src/cli_main.c)<br/>16 Commands | Human Table vs lci.report.v1 JSON | Exit Codes 0..5"]

    subgraph AnalysisPlane["1. Deterministic Analysis & Delta Plane (Zero Target Execution)"]
        PA["1. Project Analyzer (src/project_analyzer.c)<br/>lci.json + Auto-Adapters (C/C++/Go/Rust/Zig/Py/TS/.NET/JVM)<br/>Cached Manifest Digest Index (.lci/index/)"]
        CD["2. Change Detector (src/change_detector.c)<br/>Native .git/index (DIRC) Fastpath + git diff Range/Rename<br/>SHA-256 Content Verification (Never mtime-only)"]
        IA["3. Impact Analyzer (src/impact_and_selector.c)<br/>Module + File Import + Build + Observed Trace Graph<br/>Confidence: known / estimated / unknown Escalation"]
    end

    subgraph PlanningPlane["2. Optimal Selection & Resource Scheduling Plane"]
        SEL["4. Selector (src/impact_and_selector.c)<br/>Self-Lightweight Short-Circuit | 9 Selection Strategies<br/>Safe-RTS Floor + New/Fixed Test Bypass + Smith-Ratio TTFF Priority"]
        DAG["5. DAG Planner (src/dag_and_scheduler.c)<br/>Cycle Check | Kahn Priority Queue | Critical Path Bottom-Level"]
        SCH["6. Resource-aware Scheduler (src/dag_and_scheduler.c)<br/>Host CPU/RAM Admission | Min-Free-Disk Breaker | Exclusive Mutexes<br/>Cross-Worktree Slot Coordination"]
    end

    subgraph ExecutionStatePlane["3. Ultra-Lightweight Execution, State & Assurance Plane"]
        CACHE["10. Verifying-Trace Cache (src/journal_and_cache.c)<br/>12-Component SHA-256 Key | Secret Redaction | Cost-Weighted LRU GC"]
        RUN["7. Runner (src/runner.c)<br/>Trust Gate | Win32 Job Objects / POSIX pgid Tree Kill<br/>64KB Streaming Log Ring | Pre/Post-Run TOCTOU Drift Check"]
        LIS["8. Stateless Listener (src/journal_and_cache.c)<br/>Atomic Per-Run .jseg Segment Write (CRC32, 0 Lock Contention)"]
        JRN["9. Bounded Journal (src/journal_and_cache.c)<br/>Lazy On-Read Rollup (rollup.snap) | 64-Run Ring | DeFlaker/Wilson Flake Flag"]
        EVG["11. Evidence Gate (src/cli_main.c)<br/>9 Canonical States | 8-Field Omission Audit | Explicit Non-Guarantees"]
    end

    CLI --> PA --> CD --> IA --> SEL
    JRN -->|"Freshness, EWMA Cost, Failure/Flake Rates"| SEL
    CACHE <-->|"12-Component VRC Lookup"| SEL
    SEL --> DAG --> SCH --> RUN
    RUN -->|"Child Telemetry & Exit Status"| LIS --> JRN
    RUN -->|"Verified Passed Receipt (if !TOCTOU)"| CACHE
    RUN --> EVG --> CLI
```

---

## 2. Module-by-Module Responsibility & File Mapping

| Logical Component | Source Module | Core Invariants & Complexity |
|---|---|---|
| **0. Memory & Crypto Kernel** | `include/lci.h`, `src/core_base.c` | Canary-checked `lci_arena_t` ($O(1)$ phase teardown), bounds-checked `lci_buf_t`, FIPS 180-4 SHA-256, IEEE CRC32, arena JSON/JSONL parser, Win32/POSIX OS locks & metrics. |
| **1. Project Analyzer** | `src/project_analyzer.c` | Deterministic manifest discovery (`CMakeLists.txt`, `Makefile`, `go.mod`, `Cargo.toml`, `build.zig`, `pyproject.toml`, `package.json`, `*.csproj`, `pom.xml`); persisted manifest-hash index avoids re-scanning unchanged trees; zero command guessing. |
| **2. Change Detector** | `src/change_detector.c` | Distinguishes `staged`, `unstaged`, `untracked`, `commit_range`, `branch_diff`, `merge_base` drift, and `add`/`modify`/`delete`/`rename` across source/dep/build/CI/test/toolchain/env classes; native `.git/index` + SHA-256 content verification. |
| **3. Impact Analyzer** | `src/impact_and_selector.c` | Combines static manifest deps, local `#include`/`import` edges, observed history traces, and project rules; tags every closure path `known`, `estimated`, or `unknown` and widens conservatively on reflection/global triggers. |
| **4. Selector** | `src/impact_and_selector.c` | Enforces `Self-Lightweight Short-Circuit` ($\hat{T}_{\text{suite}} \le 500\text{ ms}$), 6 hard constraints ($C_{\text{gate}}, C_{\text{dep}}, C_{\text{perm}}, C_{\text{miss}}, C_{\text{unknown}}, C_{\text{res}}$), 9 selectable strategies, and Smith-ratio earliest-failure ordering. |
| **5. DAG Planner** | `src/dag_and_scheduler.c` | Deduplicates tasks, detects cycles (exit `3`), computes bottom-level critical path, and builds zero-allocation array-backed adjacency tables. |
| **6. Resource-aware Scheduler** | `src/dag_and_scheduler.c` | Adapts concurrency to CPU cores, free host RAM (coexisting peacefully with IDEs and local LLM servers), `min_free_disk_mb` circuit breaker, `exclusive_resource` locks, and cross-worktree slot tokens. |
| **7. Runner** | `src/runner.c` | Hard `Plan Only` / untrusted-repo execution block; Win32 Job Objects (`KILL_ON_JOB_CLOSE`) / POSIX `pgid` process-tree cleanup on timeout/cancel; `16 KiB` ring-buffered log streaming; pre/post-run SHA-256 TOCTOU source drift guard. |
| **8. Listener** | `src/journal_and_cache.c` | Stateless end-of-run writer emitting CRC32-sealed `.jseg` files via temp-write + fsync + atomic rename. |
| **9. Journal** | `src/journal_and_cache.c` | Lazy on-read delta fold into `rollup.snap`, event-ID deduplication, `max_journal_mb` auto-compaction, commit-drift staleness warning, and DeFlaker same-hash flip detection. |
| **10. Cache** | `src/journal_and_cache.c` | Separates Verification Result Cache (`VRC`) from native Build Artifact Caches (`BAC`, zero `.cargo`/`node_modules` duplication); 12-component SHA-256 key with secret env exclusion; cost-weighted LRU GC (`max_cache_mb`). |
| **11. Evidence Gate** | `src/cli_main.c` | Enforces 9-state task taxonomy (`passed`, `cached`, `skipped`, `failed`, `timed_out`, `cancelled`, `blocked`, `unsupported`, `unknown`), 8-field omission audit trails, and system-level non-guarantee disclosures. |

---

## 3. Multi-Worktree Concurrent AI Agent Topology

When $K$ autonomous AI agents operate concurrently in `git worktree` checkouts (`wt-1 .. wt-K`) sharing a common `.git` repository:

1. **Automatic Common-Dir Discovery**: `lci` parses each worktree's `.git` pointer file (`gitdir: /path/to/.git/worktrees/wt-k`) in `< 0.2 ms` to locate `<git_common_dir>/lci-shared/`.
2. **Execution & Mutable Artifact Isolation**: Working directories, temporary test files, and per-worktree run receipts (`<worktree>/.lci/runs/`) remain 100% isolated per worktree.
3. **Lock-Free History & Content-Addressed Cache Sharing**:
   - Completed runs write atomic `.jseg` files into `<git_common_dir>/lci-shared/journal/segments/` (`0` lock contention) and `.vrc` receipts keyed by 12-component SHA-256 into `<git_common_dir>/lci-shared/cache/vrc/`.
   - When Agent 2 modifies an unrelated module, Agent 2 immediately reuses verified `.vrc` receipts produced by Agent 1 on shared upstream dependencies, while learning from Agent 1's newly discovered test failures/flakes!
4. **Global Workstation Budget Coordination**: `<git_common_dir>/lci-shared/locks/slots/` tracks active cross-worktree worker tokens so 8 simultaneous `lci run` invocations cooperatively cap aggregate child concurrency within host CPU/RAM budgets.
5. **Mainline Advancement & Post-Integration Re-Verification**: `Change Detector` checks `merge-base(HEAD, main)` against `refs/heads/main`; if `main` advanced since the worktree branched, `lci` sets `merge_base_drift: true` and warns that passing on the isolated branch does **not** prove post-merge compatibility ($M \oplus \Delta_1 \oplus \Delta_2$).
