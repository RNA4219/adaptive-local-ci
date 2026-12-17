# Engineering Roadmap (`ROADMAP.md`)

`adaptive-local-ci` (`lci`) v1.0 delivers a complete, standalone, zero-daemon, `<10 MB` local CI and adaptive verification selection engine. Future iterations extend capabilities along four strictly bounded tracks without compromising the ultra-lightweight resource budgets.

---

## Milestone v1.0 (Current Release — Completed & Verified)
- Empirically selected zero-dependency native implementation language validated via 8-configuration lifecycle PoCs (`LANGUAGE_SELECTION.md`).
- All 11 logical components in a single standalone binary (`Project Analyzer`, `Change Detector`, `Impact Analyzer`, `Selector`, `DAG Planner`, `Resource-aware Scheduler`, `Runner`, `Listener`, `Journal`, `Cache`, `Evidence Gate`).
- Native `.git/index` + `git` delta change detection, 3-tier confidence impact closure (`known`/`estimated`/`unknown`), 9 selection strategies, and self-lightweight short-circuiting.
- Lock-free/atomic per-run `Journal` segments with lazy on-read compaction, DeFlaker/Wilson flaky candidate tracking, and 12-component Verifying-Trace `Cache` shared safely across `git worktree`s.
- Complete 16-command CLI (`init`, `inspect`, `doctor`, `plan`, `run --fast|--adaptive|--full|--audit`, `explain`, `graph`, `history`, `cache stats|verify|gc`, `benchmark`) with machine JSON output (`lci.report.v1`) and standalone reproducible benchmarks.

## Milestone v1.1 — Fine-Grained Dynamic Syscall Tracing (Optional Opt-In)
- **Linux `seccomp-unotify` / eBPF & Windows ETW File-Read Tracing**: Optional zero-daemon per-task file-access observer upgrading `estimated` test dependencies to verified dynamic file-level dependencies (Ekstazi-grade dynamic RTS without JVM instrumentation).
- **Sub-Package Test Case Granularity**: Direct test-case filter generation (`pytest -k`, `go test -run`, `cargo test -- <filter>`) mapping symbol-level AST diffs to individual test functions within large monolithic packages.

## Milestone v1.2 — Speculative Local Merge-Tree Verification for Multi-Agent Swarms
- **`lci verify-stack` / `lci verify-merge-tree`**: Non-destructively synthesize in-memory/temp-index `git merge-tree --write-tree` combinations across $K$ concurrent AI agent worktrees and run incremental `lci` verification on the combined virtual tree *before* any agent rebases or merges into `main`.

## Milestone v1.3 — Signed Local Evidence Bundles & Zero-Copy Remote CAS Federation
- **Optional Read-Only Remote VRC Pull**: Allow offline-first `lci` to optionally pull read-only signed SLSA/in-toto Verifying-Trace receipts from main-branch CI (`--remote-cache-ro`) while keeping local writes strictly isolated to prevent cache poisoning.
