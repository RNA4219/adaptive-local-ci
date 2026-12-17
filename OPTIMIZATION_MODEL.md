# Constrained Multi-Objective Verification Selection & Scheduling Model (`OPTIMIZATION_MODEL.md`)

This specification defines the formal optimization problem solved by `adaptive-local-ci` (`lci`)'s **Selector**, **DAG Planner**, and **Resource-aware Scheduler**, including its self-lightweight short-circuit guard and explicit boundary between exact optimality and constraint-preserving polynomial approximation.

---

## 1. Problem Formulation

Let a project define a universe of candidate verification tasks $\mathcal{V} = \{v_1, \dots, v_n\}$ across verification classes
$$\mathcal{K} = \{\text{format}, \text{lint}, \text{typecheck}, \text{build}, \text{unit}, \text{integration}, \text{contract}, \text{e2e}, \text{dep\_check}, \text{package}, \text{differential}, \text{custom}\}$$
connected by a directed acyclic execution dependency graph $G_{\text{task}} = (\mathcal{V}, E_{\text{task}})$ where $(u, v) \in E_{\text{task}}$ means task $u$ must succeed before $v$ executes.

Given a detected change vector $\Delta$ (distinguishing staged, unstaged, untracked, branch/commit range, merge-base drift, file add/modify/delete/move, manifest/lockfile/CI/toolchain/env mutations), an impact graph $G_{\text{imp}}$ with edge confidence labels $\kappa \in \{\text{known}, \text{estimated}, \text{unknown}\}$, a bounded historical journal state $\mathcal{J}_t$, a content-addressed verification cache $\mathcal{C}_t$, and local host budgets $(B_{\text{CPU}}, B_{\text{RAM}}, B_{\text{Disk}})$, the Selector chooses:
1. A binary selection vector $\mathbf{x} \in \{0, 1\}^n$ ($x_i = 1 \iff v_i$ is selected into the active verification plan),
2. A cache-execution partition $\mathbf{c} \in \{0, 1\}^n$ ($c_i = 1 \iff x_i = 1$ and $v_i$ has a cryptographically valid verifying-trace cache hit in $\mathcal{C}_t$, except in `--audit` / `--no-cache` modes), and
3. A precedence-valid, resource-feasible parallel schedule $\pi$ over the active execution set $\mathcal{V}_{\text{exec}}(\mathbf{x}, \mathbf{c}) = \{v_i \in \mathcal{V} \mid x_i = 1 \land c_i = 0\}$.

---

## 2. Hard Constraints (Non-Negotiable Feasibility Region $\mathcal{F}$)

Every returned plan $(\mathbf{x}, \mathbf{c}, \pi) \in \mathcal{F}$ MUST satisfy all six hard constraints simultaneously:

1. **Mandatory Quality Gate Preservation ($C_{\text{gate}}$)**:
   For every task $v_i$ marked `mandatory_always = true` under the active mode/policy, $x_i = 1$. Tasks marked `mandatory_when_affected = true` satisfy $x_i = 1$ whenever $v_i \in \text{Closure}_{\text{safe}}(\Delta)$ (and if $x_i = 0$ because provably unaffected, `Evidence Gate` records `skipped` with explicit causal audit fields—never `passed`).
2. **Task Precedence Closure ($C_{\text{dep}}$)**:
   $$(u, v) \in E_{\text{task}} \land x_v = 1 \implies x_u = 1 \;\land\; \text{finish\_or\_cached}(u) \le \text{start}(v)$$
3. **Permitted Trust & Capability Boundary ($C_{\text{perm}}$)**:
   - In `plan` (`Plan Only`) mode or untrusted repositories without explicit trust approval, $\mathcal{V}_{\text{exec}} = \emptyset$ (zero arbitrary repository command execution).
   - Tasks incompatible with host `(OS, Arch)` or missing required toolchains are never executed or marked `passed`; they transition to `unsupported` or `blocked`.
4. **Zero-Miss Soundness Floor & New/Fixed Test Bypass ($C_{\text{miss}}$)**:
   - In `--adaptive` (default) mode, deterministic dependency closure is mandatory:
     $$v_i \in \text{Reach}_{\text{known} \cup \text{estimated}}(\Delta) \implies x_i = 1$$
   - **Anthropic TIA New/Modified Bypass**: Any task $v_i$ whose test definition, command, or directly owned source/test files were newly added or modified in $\Delta$ (or has zero prior history in $\mathcal{J}_t$) forces $x_i = 1 \land c_i = 0$.
   - Probabilistic pruning (omitting a reachable task $v_i$ because estimated failure probability $\hat{p}_i < \tau$) is **disabled by default** (`allow_probabilistic_skip = false`) and forbidden unless explicitly opted in by user policy.
5. **Conservative Escalation Under Unknown Impact ($C_{\text{unknown}}$)**:
   If $\Delta$ mutates global invalidation triggers (root build scripts, lockfiles without isolated package mapping, CI config `lci.toml`, compiler/toolchain version, or modules flagged `has_dynamic_reflection_or_unknown_deps = true`), `Impact Analyzer` marks confidence `unknown` and widens $\text{Closure}_{\text{safe}}(\Delta) \to \mathcal{V}_{\text{affected\_domain}}$ (up to full verification $\mathcal{V}$).
6. **Concurrent Host Resource & Exclusive-Lock Budgets ($C_{\text{res}}$)**:
   At every instant $t$ during parallel schedule $\pi$ (including cross-worktree shared semaphore tokens):
   $$\sum_{v_i \in \text{Running}(t)} r_{\text{cpu}}(v_i) \le B_{\text{CPU}}, \quad \sum_{v_i \in \text{Running}(t)} \hat{r}_{\text{ram}}(v_i) \le B_{\text{RAM}}, \quad \text{FreeDisk} \ge B_{\text{Disk\_min}}$$
   and at most one task holds any named `exclusive_resource` mutex (e.g., `db_port_5432`, `cargo_target_lock`) at time $t$.

---

## 3. Multi-Objective Cost Function & Self-Lightweight Short-Circuit Law

### 3.1 Self-Lightweight Short-Circuit Inequality
Analyzing a repository must never cost more than running the tests it could skip. Before executing deep AST/import/history analysis stage $s$, `Selector` evaluates the fast metadata upper bound:
$$\hat{T}_{\text{total\_suite}} = \sum_{v_i \in \mathcal{V}} \hat{d}_i \le T_{\text{short\_circuit}} \quad \text{or} \quad \hat{C}_{\text{analyze}}(s) \ge \eta \cdot \widehat{\Delta T}_{\text{savable}}(s) \quad (\eta = 0.25)$$
- **Small-Project Fast Path**: When total suite estimated runtime $\hat{T}_{\text{total\_suite}} \le 500\text{ ms}$ (or file count $|\mathcal{F}| \le 32$ and $|\mathcal{V}| \le 4$ with sub-second tasks), `Selector` skips deep transitive file-import parsing and schedules the direct deterministic DAG in $< 2\text{ ms}$, recording `selection_strategy = "small_suite_full_fastpath"`.

### 3.2 Hierarchical Optimization Objectives Over Feasible Plans $\mathcal{F}$
Within $\mathcal{F}$, `lci` optimizes two coupled objectives:

1. **Minimal Active Execution Cost (Selection & Verifying-Trace Cache Pruning)**:
   Minimize total expected compute/I/O work while satisfying $C_{\text{gate}} \land C_{\text{miss}} \land C_{\text{unknown}}$:
   $$J_{\text{work}}(\mathbf{x}, \mathbf{c}) = C_{\text{select}} + \sum_{i=1}^n x_i (1 - c_i) \bigl(\alpha_T \hat{d}_i + \alpha_{\text{CPU}} \hat{u}_i + \alpha_{\text{IO}} \hat{w}_i\bigr)$$
   Because `--adaptive` forbids unsound omission of reachable tasks, the unique minimal-work sound selection vector $\mathbf{x}^*$ under deterministic reachability is the **exact minimal upward-closed subset** containing $\text{Closure}_{\text{safe}}(\Delta) \cup \mathcal{V}_{\text{mandatory}}$, computed in linear time $O(|V_{\text{imp}}| + |E_{\text{imp}}|)$ via reverse-dependency BFS!

2. **Expected Time-to-First-Failure (`TTFF`) & Makespan ($T_{\max}$) Under Schedule $\pi$**:
   Given the selected active tasks $\mathcal{V}_{\text{exec}}$, let each task $v_i$ have calibrated failure indicator score $\hat{P}_{\text{fail}}(v_i)$ and expected duration $\hat{d}_i > 0$ estimated from `Journal` $\mathcal{J}_t$:
   $$\hat{P}_{\text{fail}}(v_i) = \text{clip}_{[p_{\min}, 0.99]}\!\left( w_{\text{rec}} \mathbb{I}[\text{failed\_last\_run}_i] + w_{\text{rate}} \frac{f_i + \alpha_0}{n_i + \alpha_0 + \beta_0} + w_{\text{new}} \mathbb{I}[\text{new\_or\_modified}_i] + w_{\text{direct}} \mathbb{I}[\text{direct\_hit}_i] \right)$$
   - For **single-machine unconstrained ordering** (Smith's Ratio Rule, 1956), ordering independent tests in descending ratio $\rho_{\text{fail}}(v_i) = \hat{P}_{\text{fail}}(v_i) / \max(\hat{d}_i, d_{\text{floor}})$ **provably minimizes expected time to first failure** $\mathbb{E}[\text{TTFF}]$.
   - For **precedence-constrained parallel machines with resource capacities** ($P \mid \text{prec}, \text{res} \mid C_{\max}, \mathbb{E}[\text{TTFF}]$), exact joint minimization of makespan and $\mathbb{E}[\text{TTFF}]$ is strongly **NP-hard** (Ullman 1975 / Garey & Johnson).

---

## 4. Solver Regimes & Explicit Optimality vs. Approximation Honesty

`lci` selects its solver by DAG size $|\mathcal{V}_{\text{exec}}|$ and explicitly stamps `optimality_class` in every JSON plan output:

| Problem Regime | Algorithm Used in `lci` | Complexity | Mathematical Guarantee & `optimality_class` Label |
|---|---|---|---|
| **1. Sound Deterministic Selection ($\mathbf{x}^*$)** | Reverse-dependency BFS closure + global trigger escalation + mandatory gate union | $O(\|V\| + \|E\|)$ | **`exact_minimal_sound_closure`** (Unique minimal subset satisfying $C_{\text{gate}} \land C_{\text{dep}} \land C_{\text{miss}} \land C_{\text{unknown}}$ under given impact graph $G_{\text{imp}}$). |
| **2. Tiny Independent / Chain Schedule** ($\|\mathcal{V}_{\text{exec}}\| = 1$ or single worker $m=1$ with $E_{\text{task}} = \emptyset$) | Exact Smith's Rule sorting by $\hat{P}_{\text{fail}}(v_i) / \hat{d}_i$ | $O(k \log k)$ | **`exact_ttff_optimal_under_estimates`** (Exact expected-TTFF minimizer for $1 \parallel \mathbb{E}[\text{TTFF}]$ given $(\hat{P}_{\text{fail}}, \hat{d})$). |
| **3. General Precedence / Parallel Resource-Constrained DAG** ($\|\mathcal{V}_{\text{exec}}\| \ge 2$ with task dependencies or $m > 1$ workers) | **Critical-Path + Failure-Density Priority List Scheduling**:<br/>$\text{Score}(v_i) = \gamma_{\text{fail}} \frac{\hat{P}_{\text{fail}}(v_i)}{\hat{d}_i} + \gamma_{\text{cp}} \frac{\text{BottomLevel}(v_i)}{T_{\text{cp}}}$<br/>dispatched greedily via event-driven Kahn ready-heap subject to $(B_{\text{CPU}}, B_{\text{RAM}}, \text{Mutex})$ | $O(\|V\| \log \|V\| + \|E\|)$ | **`feasible_priority_approximation`** (Provably satisfies 100% of hard constraints $\mathcal{F}$; Graham list-scheduling bound $T_p \le (2 - 1/p) T_{\text{opt}}$ on pure CPU makespan; **explicitly NOT claimed as globally optimal**). |

---

## 5. Comparison of the 9 Selection Strategies Supported & Evaluated

`lci` implements and benchmarks these 9 distinct strategies cleanly so their empirical precision/recall/latency Pareto frontier is verifiable in `lci benchmark` and `BENCHMARK_RESULTS.md`:

1. **`fixed_rules`**: Static category/command list regardless of changed paths.
2. **`path_filter`**: Glob/directory prefix matching (`paths:` style, analogous to GitHub Actions; unsound on cross-module imports).
3. **`dependency_closure`**: Static module + package transitive reverse-dependency closure (`rdeps`).
4. **`safe_rts`**: `dependency_closure` + file-level import graph + global config/lockfile/toolchain fail-closed escalation + `unknown` boundary widening.
5. **`history_priority`**: Full or affected set ordered by `Journal` failure recency, empirical failure rate, and test duration (`Smith ratio`), plus new/fixed test boost.
6. **`probabilistic_priority`**: Bayesian Beta-Binomial smoothed failure probability + Flake Wilson score ordering (used for **ordering only** unless policy unlocks pruning).
7. **`predictive_pts_optin`**: Feature-weighted score (`direct_diff`, `hop_distance`, `recent_fail_rate`, `co_failure_correlation`, `cost_ms`) pruning low-risk tail tests—**disabled by default** (`--allow-unsound-pts` required; stamped `guarantee_level = "probabilistic_subset"`).
8. **`risk_based`**: Combines `safe_rts` with blast-radius weights (security/ABI/migration/public-contract modules trigger additional contract/differential/integration gates).
9. **`hybrid_adaptive` (`--adaptive` Default)**: Self-lightweight short-circuit guard + `safe_rts` + observed dynamic trace edges from `Journal` + Verifying-Trace `Cache` + `risk_based` gate promotion + `probabilistic_priority` earliest-failure scheduling.
