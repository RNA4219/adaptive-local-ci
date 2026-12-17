# Engineering Roadmap (`ROADMAP.md`)

`adaptive-local-ci` (`lci`) v1.0 delivers a complete, standalone, zero-daemon, `<10 MB` local CI and adaptive verification selection engine. Future iterations extend capabilities along four strictly bounded tracks without compromising the ultra-lightweight resource budgets.

---

## Milestone v1.0 (Current Release — Completed & Verified)
- Empirically selected zero-dependency native implementation language validated via 8-configuration lifecycle PoCs (`LANGUAGE_SELECTION.md`).
- All 11 logical components in a single standalone binary (`Project Analyzer`, `Change Detector`, `Impact Analyzer`, `Selector`, `DAG Planner`, `Resource-aware Scheduler`, `Runner`, `Listener`, `Journal`, `Cache`, `Evidence Gate`).
- Native `.git/index` + `git` delta change detection, 3-tier confidence impact closure (`known`/`estimated`/`unknown`), 9 selection strategies, and self-lightweight short-circuiting.
- Lock-free/atomic per-run `Journal` segments with lazy on-read compaction, DeFlaker/Wilson flaky candidate tracking, and 12-component Verifying-Trace `Cache` shared safely across `git worktree`s.
- Complete 16-command CLI (`init`, `inspect`, `doctor`, `plan`, `run --fast|--adaptive|--full|--audit`, `explain`, `graph`, `history`, `cache stats|verify|gc`, `benchmark`) with machine JSON output (`lci.report.v1`) and standalone reproducible benchmarks.

## Milestone v1.1 (Current Release — Completed & Verified)
- **3-OS Native CI & Release Automation**: Automated Linux (`x86_64`), macOS (`arm64` / `x86_64`), and Windows (`x86_64`) `-Werror` build, full `pytest` verification, self-dogfooding, and `SHA256SUMS.txt` binary release pipelines.
- **Deep Deterministic Monorepo Auto-Analysis (`lci init`)**: Native zero-dependency parsers for Cargo virtual/mixed workspaces (glob `members`, `exclude`, inter-crate `path`/workspace deps), `pnpm-workspace.yaml` / `package.json` workspaces (`workspace:*` cross-package deps & selective `scripts`), `go.work` multi-module graphs, `pyproject.toml` `[tool.uv.workspace]` + `uv.lock`, and accurate `Makefile` / `CMakeLists.txt` target detection.
- **Sub-Package Test-Case Narrowing (`--sub-package`)**: Opt-in sound narrowing for pure test-file edits (`pytest`, `go test -run`, `cargo test --test` / `-- <fn>`, `vitest`/`jest`) with conservative full-module fallback on shared fixtures or production source edits and strict cache isolation (partial receipts never populate full-module VRC keys).
- **Zero-Daemon Dynamic File-Access Observation (`--trace-deps`)**: Opt-in per-task runtime file-access capture (Python `sys.addaudithook` across Windows/macOS/Linux + Linux `strace` fallback for native binaries) persisting dynamically discovered cross-module dependencies to `.lci/index/observed_deps.tsv` for subsequent impact closure and cache invalidation.
- **Unicode & Space-Safe Path Hardening + One-Shot `--trust`**: Verified execution across repositories and module paths containing spaces and non-ASCII UTF-8 characters, plus explicit `lci run --trust` for dogfooding untrusted-by-default `lci.json` configs.

## Milestone v1.2 — Speculative Local Merge-Tree Verification for Multi-Agent Swarms
- **`lci verify-stack` / `lci verify-merge-tree`**: Non-destructively synthesize in-memory/temp-index `git merge-tree --write-tree` combinations across $K$ concurrent AI agent worktrees and run incremental `lci` verification on the combined virtual tree *before* any agent rebases or merges into `main`.

## Milestone v1.3 — Signed Local Evidence Bundles & Zero-Copy Remote CAS Federation
- **Optional Read-Only Remote VRC Pull**: Allow offline-first `lci` to optionally pull read-only signed SLSA/in-toto Verifying-Trace receipts from main-branch CI (`--remote-cache-ro`) while keeping local writes strictly isolated to prevent cache poisoning.
