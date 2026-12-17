# Execution Listener & Bounded Journal Policy (`JOURNAL_POLICY.md`)

`adaptive-local-ci` (`lci`) separates **execution outcome collection (`Listener`)** from **history querying (`Selector`)** via a crash-safe, bounded, zero-daemon **`Journal`**, reconstructing Anthropic's May 2026 TIA architecture for single-PC multi-agent operation.

---

## 1. Storage Architecture Evaluation & Selection

Before fixing the `Journal` format, four candidate storage mechanisms were evaluated against `lci`'s zero-dependency, `<20 ms` startup, multi-worktree concurrency, and crash-recovery requirements:

| Candidate Store | External Dep | Concurrent Multi-Worktree Writes | Read Latency (`1,000` tasks) | Crash Recovery | Verdict for `lci` |
|---|---|---|---|---|---|
| **1. External RDBMS / Redis** | Server daemon | High | ~1–5 ms (IPC) | WAL | **Rejected** (Violates 0-daemon / 0-external-DB rule). |
| **2. Embedded SQLite (`sqlite3.c`)** | ~270 KLOC C amalgamation (`+0.8 MB` binary, `+8s` cold compile) | Good in WAL mode, but `SQLITE_BUSY` lock contention across worktrees on Windows/networked drives | ~2–4 ms | WAL + shm | Viable, **but** leaves `.sqlite-wal`/`.sqlite-shm` sidecars and adds `~850 KB` binary weight for simple key-ring rollups. |
| **3. Monolithic Single JSON File** | 0 | **Poor** (Full rewrite O(N) on every run; high lock contention across parallel agents) | ~5–25 ms | Atomic rename | **Rejected** (Violates Anthropic TIA v0 lesson: O(N) rewrite bottleneck under bursty runs). |
| **4. Hybrid Segment-WAL + Compacted Binary/Record Rollup** (**Selected**) | **0** (`0 KB` deps) | **Lock-free / micro-locked $O(1)$ per-run segment append** (`segments/<epoch_us>_<pid>_<seq>.jseg`) | **`< 1.0 ms`** (Fixed-stride binary/TSV rollup snapshot + delta fold of only new segments) | **Per-record CRC32 + idempotent `event_id` deduplication** | **Adopted**: Zero external deps, zero `SQLITE_BUSY` stalls across concurrent agent worktrees, instant crash recovery, bounded size. |

---

## 2. Data Flow: `Listener` $\to$ `Journal Segments` $\to$ `Lazy Rollup` $\to$ `Selector`

1. **`Listener` (Write Path — End of `lci run`)**:
   - Collects per-task execution telemetry: `event_id` (`SHA-256` of `run_id + task_id + attempt`), `timestamp_ms`, `worktree_id`, `head_commit`, `merge_base_commit`, `tree_delta_hash`, `task_id`, `task_input_hash`, `status` (9-state enum), `exit_code`, `wall_ms`, `cpu_ms`, `peak_ram_mb`, `failure_signature`, `os_arch`, `policy_version`, and `observed_dep_hints`.
   - Writes a single self-contained segment file `.lci/journal/segments/<ts_ms>_<pid>_<nonce>.jseg` via temp-write + `FlushFileBuffers`/`fsync` + atomic rename (`MoveFileExW` / `rename`).
   - **Crash Safety**: If a power loss or `SIGKILL` occurs mid-write, only an unrenamed `.tmp` file exists (ignored by readers and cleaned on next GC); committed `.jseg` files carry a trailing CRC32 checksum so truncated records are deterministically rejected.
   - **Concurrent Multi-Worktree Safety**: Because each finishing `lci run` writes its own uniquely named `.jseg` file in `<git_common_dir>/lci-shared/journal/segments/`, **16 concurrent AI agents finishing at the exact same millisecond experience zero writer lock contention**.

2. **`Journal` Lazy On-Read Rollup & Compaction (`Selector` Startup & `Journal Compaction`)**:
   - `Selector` loads `.lci/journal/rollup.snap` (compact per-task summary table) and scans `segments/` for any `.jseg` files newer than `rollup.snap`'s recorded segment set.
   - **Deduplication & Ordering**: Events are sorted deterministically by `(timestamp_ms, event_id)` and deduplicated via a bounded rolling Bloom/ring set of recent `event_id`s so replayed or interrupted runs never double-count.
   - When uncompacted `.jseg` count exceeds `64` files or `2 MB`, `lci` acquires a non-blocking compaction lock (`rollup.lock`): if acquired, it atomically writes a fresh `rollup.snap` and unlinks folded `.jseg` files ( optionally archiving compressed summary blocks up to `max_journal_mb = 16 MB`); if another worktree is already compacting, `Selector` simply folds the remaining `.jseg` files in memory in `< 2 ms` without blocking!

---

## 3. Per-Task Bounded State & Statistical Flake / Staleness Rules

For every known `task_id`, `rollup.snap` maintains a **fixed-size bounded record** (preventing Anthropic v0's 660 GiB unbounded per-test history growth):
- `ring_outcomes_64` (64-bit bitmask of last 64 pass/fail outcomes) + `ring_count`
- `ewma_wall_ms`, `ewma_cpu_ms`, `max_observed_ram_mb`
- `last_run_epoch_s`, `last_head_commit`, `last_task_input_hash`
- `same_hash_flip_count` (count of pass $\leftrightarrow$ fail transitions on the **exact same `task_input_hash`**, per *DeFlaker* invariant!)
- `consecutive_failures`, `last_failure_reason`

### Mandatory Safety Invariants
1. **Staleness Detection & Explicit Reporting**:
   - `Selector` compares current `HEAD` commit and `now_epoch_s` against `rollup.snap`:
     - If `HEAD != last_journal_head_commit` (e.g., after `git pull` or branch switch) or `age > stale_history_threshold_s` (default `86400s`), `lci` stamps `history_freshness = "stale_commit_drift"` (or `"stale_age"`), surfaces this in `lci plan` / `lci explain` / JSON output, and **forbids any history-dependent suppression**.
2. **New, Modified, and Repaired Test Protection**:
   - If a task is absent from `rollup.snap` (`cold_new_task`) OR its current `task_input_hash != last_task_input_hash` (meaning the test or its direct code was modified/fixed!), it receives `new_or_modified_boost` and is **never excluded by historical state**.
3. **Flaky & Known-Failure Honesty**:
   - A task with `same_hash_flip_count >= 2` (and Wilson 95% lower bound $> 0.01$ on flip rate) is tagged `flaky_candidate = true`.
   - **Strict Prohibition**: `flaky_candidate` or `known_failing` tasks are **NEVER silently marked `passed` or silently omitted from mandatory gates**. Instead, `lci` disables caching for `flaky_candidate` tasks, annotates failures with `flaky_candidate: true` + historical flip rate so engineers/AI agents don't misdiagnose mainline flakes, and supports explicit policy-configured bounded retry (`max_flake_retries`, default `0` in `--audit`/`--full`) where a retry pass is explicitly reported with `flaky_retried: true` in Evidence Gate metadata.
