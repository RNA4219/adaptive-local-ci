# CLI, Exit Codes, and Machine JSON Interface Contracts (`INTERFACE_CONTRACTS.md`)

`adaptive-local-ci` (`lci`) separates human-readable terminal summaries from deterministic, low-token machine JSON envelopes (`--json`) designed for external AI coding agents, Git hooks, Merge Queues, and orchestrators (including external CI orchestrators and multi-agent runners).

---

## 1. Complete CLI Command Surface

```text
lci [--repo <path>] [--config <path>] [--shared-state <path>] [--json] [--quiet] <subcommand> [flags]
```

| Subcommand | Mode / Purpose | Executes Target Project Commands? | Key Flags |
|---|---|---|---|
| `lci init` | Deterministically analyzes project languages/manifests and writes initial `lci.json` / `.lci/` structure (never executes untrusted scripts). | **No** | `--force`, `--trust` |
| `lci inspect` | Runs `Project Analyzer` + `Change Detector` + `Impact Analyzer`, outputting detected languages, build/test adapters, workspace modules, and current delta $\Delta$. | **No** | `--base <rev>`, `--range <a..b>`, `--json` |
| `lci doctor` | Verifies `lci` binary self-health, host CPU/RAM/Disk budgets, Git repository/worktree topology, detected toolchain versions, and `.lci/` cache/journal integrity. | **No** (Only version probes of system compilers/git) | `--strict`, `--json` |
| `lci plan` | **Plan Only Mode**: Generates full verification plan (selected tasks, omitted tasks + 8-field audit reasons, DAG edges, cost estimates, optimality class, guarantee boundaries). | **NEVER** (Hard-enforced 0 child project commands) | `--fast`, `--adaptive` (default), `--full`, `--audit`, `--sub-package`, `--base <rev>`, `--json` |
| `lci run --fast` | **Fast Mode**: Inner-loop feedback; prioritizes directly affected low-cost `format`/`lint`/`typecheck`/`unit` tasks; explicitly marks gate `fast_partial_only` if higher-tier gates were deferred. | Yes (if repo trusted) | `--jobs <N>`, `--ram-budget-mb <M>`, `--disk-min-mb <D>`, `--fail-fast`, `--timeout-ms <T>`, `--sub-package`, `--trace-deps`, `--trust`, `--json` |
| `lci run --adaptive` | **Adaptive Mode (Default)**: Full `safe_rts` + observed trace closure + Verifying-Trace `Cache` + `Journal` earliest-failure priority scheduling + `Evidence Gate`. | Yes (if repo trusted) | Same as above + `--allow-unsound-pts` (off by default) |
| `lci run --full` | **Full Mode**: Executes all configured verifications for the host platform (bypasses selection pruning and VRC cache skips) for baseline audit & regression confirmation. | Yes (if repo trusted) | `--jobs <N>`, `--keep-going`, `--json` |
| `lci run --audit` | **Audit Mode**: Disables cache skips, runs `Adaptive` selection alongside `Full` execution comparison, checks `Journal` freshness & cache accuracy, and flags any discrepancy (`miss` or `stale_cache`). | Yes (if repo trusted) | `--json` |
| `lci explain [<task_id>]` | Explains exact causal chain why each task (or a specific `<task_id>`) was selected, prioritized, cached, or skipped, plus confidence (`known`/`estimated`/`unknown`) and non-guarantees. | **No** | `--base <rev>`, `--json` |
| `lci graph` | Exports module dependency graph & verification task DAG (adjacency JSON or DOT format), cycle check, and critical path. | **No** | `--format <json\|dot>`, `--json` |
| `lci history` | Queries compacted `Journal` rollup: task failure rates, EWMA durations, peak RAM, `flaky_candidate` flags, and `history_freshness`. | **No** | `--flaky-only`, `--limit <K>`, `--json` |
| `lci cache stats` | Reports 5-category resource usage (`CAT-1..5`), VRC hit rate, saved compute time, journal segment counts, and quota headroom. | **No** | `--json` |
| `lci cache verify` | Cryptographically verifies all `.vrc` cache records and `.jseg` / `rollup.snap` CRC32/SHA-256 checksums, purging corrupted entries. | **No** | `--repair`, `--json` |
| `lci cache gc` | Runs deterministic cost-weighted LRU cache eviction and `Journal` segment compaction within disk budget (`--max-cache-mb`, `--max-journal-mb`). | **No** | `--max-cache-mb <M>`, `--aggressive`, `--json` |
| `lci benchmark` | Runs built-in micro-benchmarks (`startup`, `index`, `impact_closure`, `dag_plan`, `cache_lookup`, `journal_rollup`) and outputs measured ms/RAM against the engine resource budgets. | **No** | `--iterations <N>`, `--json` |

---

## 2. Deterministic Exit Code Contract

External agents and CI scripts can branch deterministically on `lci`'s exit code without scraping human prose:

| Exit Code | Symbolic Name | Meaning |
|---:|---|---|
| **`0`** | `LCI_EXIT_OK` | Command succeeded; in `lci run`, all required applicable gates satisfied (`passed` or lawful `cached`/`skipped` under active mode). |
| **`1`** | `LCI_EXIT_VERIFICATION_FAILED` | One or more executed verification tasks returned `failed` or `timed_out`. |
| **`2`** | `LCI_EXIT_GATE_OR_AUDIT_VIOLATION` | Policy/Audit gate failed (e.g., `--audit` detected selection/cache discrepancy, mandatory task `unsupported` under `--require-all-platforms`, or `--fast` run checked with `--require-integration-ready`). |
| **`3`** | `LCI_EXIT_BLOCKED_OR_UNTRUSTED` | Execution safely halted before running unsafe commands: untrusted repository (`lci.json` not trusted / `--trust` not granted), insufficient free disk budget (`< min_free_disk_mb`), or DAG cycle detected. |
| **`4`** | `LCI_EXIT_STALE_OR_TOCTOU_DRIFT` | Source files mutated *during* `lci run` (`TOCTOU` invalidation) or `main` merge-base drift violated `--require-fresh-base`; caller must re-run `lci`. |
| **`5`** | `LCI_EXIT_USAGE_OR_CONFIG_ERROR` | Invalid CLI arguments or malformed `lci.json` / `lci.toml` configuration schema. |

---

## 3. Configuration Schema (`lci.json`)

`lci init` generates (and users/adapters extend) a human- and machine-editable JSON configuration (`schema_version: 1`) requiring zero external YAML/DSL parsers:

```json
{
  "schema_version": 1,
  "project_name": "example-polyglot-repo",
  "trusted": true,
  "budgets": {
    "max_parallel_jobs": 0,
    "max_ram_mb": 4096,
    "min_free_disk_mb": 512,
    "max_cache_mb": 64,
    "max_journal_mb": 16,
    "default_timeout_ms": 120000
  },
  "global_invalidate_paths": ["lci.json", ".github/workflows/", "rust-toolchain.toml"],
  "modules": [
    {
      "id": "core",
      "path": "crates/core",
      "language": "rust",
      "deps": [],
      "dep_confidence": "known",
      "lockfiles": ["Cargo.lock"],
      "build_files": ["Cargo.toml", "crates/core/Cargo.toml"]
    }
  ],
  "tasks": [
    {
      "id": "core:unit",
      "module": "core",
      "category": "unit",
      "command": "cargo test -p core --lib",
      "workdir": ".",
      "deps": ["core:build"],
      "mandatory": true,
      "tier": 1,
      "cache_policy": "hermetic_deterministic",
      "exclusive_resource": "cargo_target",
      "supported_os": ["windows", "linux", "macos"],
      "est_ms": 1200,
      "est_ram_mb": 256,
      "env_inputs": ["RUSTFLAGS"]
    }
  ]
}
```

---

## 4. Machine JSON Output Envelope (`--json`) for AI Agents & Orchestrators

Every subcommand `lci <cmd> --json` response adheres to the `lci.report.v1` JSON schema (`lci --version --json` emits `lci.version.v1`):

```json
{
  "schema": "lci.report.v1",
  "command": "run",
  "mode": "adaptive",
  "exit_code": 0,
  "gate_status": "passed",
  "optimality_class": "feasible_priority_approximation",
  "selection_strategy": "hybrid_adaptive",
  "timings_ms": {
    "change_detect_ms": 2.4,
    "impact_and_select_ms": 1.8,
    "dag_plan_ms": 0.3,
    "execution_wall_ms": 342.0,
    "journal_commit_ms": 0.9,
    "total_wall_ms": 347.4
  },
  "change_summary": {
    "base_ref": "HEAD",
    "merge_base_drift": false,
    "staged_count": 0,
    "unstaged_count": 2,
    "untracked_count": 0,
    "global_invalidation": false,
    "changed_files": [
      {"path": "crates/core/src/lib.rs", "kind": "modified", "category": "source"}
    ],
    "impact_scope": {
      "known_modules": ["core", "cli"],
      "estimated_modules": [],
      "unknown_escalation": false
    }
  },
  "history_freshness": {
    "state": "fresh",
    "compacted_runs": 42,
    "unfolded_segments_merged": 1
  },
  "plan_and_results": {
    "selected_tasks": [
      {
        "id": "core:unit",
        "category": "unit",
        "status": "passed",
        "priority_score": 1100,
        "selection_reason": "direct_module_change+recent_failure_boost",
        "wall_ms": 210.5,
        "peak_ram_mb": 48.2,
        "exit_code": 0,
        "failure_reason": null,
        "flaky_candidate": false
      },
      {
        "id": "cli:unit",
        "category": "unit",
        "status": "cached",
        "priority_score": 100,
        "selection_reason": "transitive_rdep_of:core",
        "cache_key": "8f3c...a912"
      }
    ],
    "omitted_tasks": [
      {
        "task_id": "web:unit",
        "status": "skipped",
        "omission_reason": "unaffected_by_delta",
        "related_changes": ["crates/core/src/lib.rs"],
        "dependencies_evaluated": ["web -> api (known, disjoint from core)"],
        "history_referenced": {"freshness": "fresh", "flaky": false},
        "policy_applied": "adaptive_safe_rts_v1",
        "decision_assumptions": ["No undeclared cross-workspace file reads"],
        "non_guaranteed_scope": ["Browser E2E & remote Linux/macOS matrix"]
      }
    ],
    "unverified_surfaces": ["remote_ci_matrix", "linux_macos_host_tasks", "post_merge_concurrent_branches"],
    "rerun_targets": []
  },
  "non_guarantees": [
    "Local CI pass does not guarantee remote multi-OS matrix CI, post-merge semantic compatibility with concurrent branches, or production deployment safety."
  ]
}
```
