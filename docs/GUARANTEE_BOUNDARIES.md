# Evidence Gate & Epistemic Guarantee Boundaries (`GUARANTEE_BOUNDARIES.md`)

`adaptive-local-ci` (`lci`) enforces strict epistemic honesty through its **Evidence Gate**. Unexecuted, cached, unverified, unsupported, or mid-run mutated checks are **never** conflated with a fresh `passed` verification.

---

## 1. Canonical 9-State Task & Gate Taxonomy

Every task in an `lci` verification plan and execution report carries exactly one of the nine canonical states:

| State | Meaning | Counts as Fresh Execution? | Allows Mandatory Gate Pass? |
|---|---|---|---|
| **`passed`** | Task command executed to completion in current run with exit code `0`, valid output contract, and zero mid-run source mutation. | Yes | **Yes** |
| **`cached`** | Task execution was skipped because its cryptographic **Verifying Trace** (all declared source/dep file SHA-256 digests, lockfile, config, command, toolchain version, OS/arch, allowlisted env vars, policy version) matched a prior `passed` receipt, and cache reuse is permitted by mode (`--fast`, `--adaptive`). | No (Replayed receipt) | **Yes** in `--fast`/`--adaptive` (stamped `verdict_basis = "passed_with_cache"`); **Re-executed** in `--full`/`--audit`. |
| **`skipped`** | Task was deterministically excluded by `Selector` (e.g., unaffected by $\Delta$ under `safe_rts`, or higher-tier task excluded in `--fast`). Requires full omission audit record. | No | Only if task is **not** affected by $\Delta$ under sound closure (in `--fast`, omitting affected Tier-2 tasks marks overall gate `fast_partial_only`, NOT integration-ready!). |
| **`failed`** | Task executed and returned non-zero exit code (or failed output/differential invariant). | Yes | **No** (Fails gate) |
| **`timed_out`** | Task exceeded its configured `timeout_ms`; `Runner` terminated its entire OS process tree cleanly. | Partial (Aborted) | **No** (Fails gate; separated from SUT assertion failure) |
| **`cancelled`** | Task was aborted due to user `SIGINT`/`Ctrl-C`, `--fail-fast` sibling failure, or budget preemption. | No / Aborted | **No** |
| **`blocked`** | Task could not start because an upstream dependency task `failed`/`timed_out`/`cancelled`, or host resource safety circuit breaker (`insufficient_disk_budget`, `untrusted_repo_command_blocked`) fired. | No | **No** |
| **`unsupported`** | Task requires a different OS, CPU architecture, or unavailable optional toolchain (e.g., macOS `otool` task inspected on Windows). | No | **No** for cross-platform release readiness; explicitly listed under `unverified_surfaces` so callers know remote/matrix CI is still required. |
| **`unknown`** | Impact boundary could not be statically bounded, history/cache integrity failed validation, or **source files mutated during execution (`TOCTOU_SOURCE_DRIFT`)**, invalidating the run receipt. | Invalidated | **No** (Fail-closed escalation or re-run required) |

---

## 2. Mandatory Omission Audit Record (Recorded for Every `skipped` or `cached` Task)

Whenever `lci` omits executing a task (`skipped` or `cached`), the JSON report and `lci explain` emit all 8 mandatory audit fields:

1. `task_id`: Identifier and category of the omitted verification.
2. `omission_reason`: Structured reason code (`unaffected_by_delta`, `verifying_trace_cache_hit`, `fast_mode_tier_deferral`, `host_os_unsupported`).
3. `related_changes`: Exact changed files/modules $\Delta$ evaluated against this task.
4. `dependencies_evaluated`: Direct and transitive dependency chain + confidence level (`known` / `estimated` / `unknown`).
5. `history_referenced`: `Journal` sequence watermark, last run commit/timestamp, failure rate, flake flag, and `history_freshness` (`fresh`, `commit_drift_warning`, `cold_empty`).
6. `policy_applied`: Active mode (`fast`, `adaptive`, `full`, `audit`, `plan`) and policy version hash.
7. `decision_assumptions`: Explicit assumptions enabling omission (e.g., *"No undeclared cross-package filesystem reads outside declared workspace dependencies"*).
8. `non_guaranteed_scope`: What remains unverified by omitting this task (e.g., *"Cross-OS runtime behavior on Linux/macOS and undeclared external service contract changes"*).

---

## 3. Mid-Run Source Mutation Detection (Input Snapshot Verification / TOCTOU Guard)

In multi-agent or active-editing environments, an AI agent or developer may edit a file *while* `lci run` is executing tests:
1. **Pre-Execution Snapshot**: Before launching the DAG, `Change Detector` records `(path, size, content_sha256)` for all dirty/affected input files (`pre_run_input_digest`).
2. **Post-Execution Verification**: Immediately after child processes finish and before `Listener` commits `passed` cache keys or `Evidence Gate` emits a green exit code, `lci` re-hashes the touched input set (`post_run_input_digest`).
3. **Automatic Invalidation**: If `pre_run_input_digest != post_run_input_digest`, affected task results are downgraded from `passed` to **`unknown` (`reason = "source_modified_during_execution"`)**, cache persistence is aborted (preventing cache poisoning!), and `lci` exits with non-zero status (`exit_code = 4`, `rerun_required = true`).

---

## 4. Explicit System-Level Non-Guarantees

`lci` prints and encodes in `gate_summary.non_guarantees` four structural boundaries that local CI can **never** claim on its own:
1. **Local Pass $\neq$ Remote Matrix CI Pass**: Host OS/arch/env differences, kernel-specific behavior, and `unsupported` platform tasks still require remote/containerized matrix CI.
2. **Pre-Integration Branch Pass $\neq$ Post-Merge Mainline Pass**: By the Non-Compositionality Law ($\text{Verify}(M \oplus \Delta_1) \land \text{Verify}(M \oplus \Delta_2) \not\Rightarrow \text{Verify}(M \oplus \Delta_1 \oplus \Delta_2)$), two concurrent agent worktrees passing locally can still semantically conflict upon merge. `lci` detects `merge_base` drift when `main` advances and flags `reverify_against_updated_main = true`.
3. **Local Pass $\neq$ Production / Release Safety**: Stateful DB migrations, production traffic distributions, external third-party API drift, and cryptographic SLSA L3 isolated-builder provenance cannot be established on a developer workstation.
4. **Finite Zero-Miss Benchmark $\neq$ Universal Proof of Zero Escapes**: Unsound dynamic reflection, runtime environment mutations, or incomplete project test suites (`Full` mode oracle gaps) remain bounded risks documented in `LIMITATIONS.md`.
