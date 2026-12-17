# Design Foundations & Primary Literature (`REFERENCES.md`)

`adaptive-local-ci` (`lci`) is a standalone, zero-daemon, zero-runtime-dependency ISO C11 local CI engine whose architecture synthesizes lessons from production CI post-mortems, polyglot open-source pipelines, and academic regression-testing and build-system research.

---

## 1. Production Systems & Engineering Post-Mortems

### 1.1 Scaling Test Impact Analysis Under High-Concurrency Coding
- **Source**: Sachin Malhotra, *"Agentic coding is straining CI. Here's how we scaled test impact analysis at Anthropic"* (September 2026) — https://claude.com/resources/articles/agentic-coding-is-straining-ci-heres-how-we-scaled-test-impact-analysis-at-anthropic
- **Key Lessons Adapted for Single-Workstation Execution**:
  1. **Decoupled `Listener` -> `Journal` -> `Selector`**: Instead of a resident stateful service, `lci` writes CRC32-sealed per-run `.jseg` WAL segments on exit (`0` lock contention across concurrent `git worktree` checkouts) and lazily folds them into `rollup.snap` on read (`lag == 0`).
  2. **Unconditional New & Repaired Test Bypass**: Live working-tree delta detection always overrides historical records so newly added or edited tests are never skipped by stale history.
  3. **Explicit History Freshness**: Commit drift (`HEAD != last_journal_head`) and history age are surfaced explicitly in `history_freshness`.

### 1.2 Delta-Proportional Local Discovery
- **Source**: Anthropic Source Control Team, *"Redesigning source control at Anthropic"* (October 2026) — https://www.anthropic.com/research/redesigning-source-control
- **Where `lci` Diverges**: Unlike server-backed custom VCS designs, `lci` is strictly offline-first, zero-daemon, and 100% compatible with standard Git and `git worktree`.
- **Principles Transferred**: $O(|\Delta|)$-oriented native `.git/index` (`DIRC`) delta discovery paired with mandatory SHA-256 content verification on lockfiles/configs/candidates, cross-worktree content-addressed `.vrc` sharing under `<git_common_dir>/lci-shared/`, bounded LRU storage quotas, and streaming ring-buffered child logs.

### 1.3 Polyglot Quality Gates (`Meltype`)
- **Source**: https://github.com/meltype/Meltype
- **Principles Abstracted**: Layered verification tiers (`format` -> `lint`/`typecheck` -> `build` -> `unit`/`contract` -> `integration`/`e2e`/`differential` -> `package`), host OS/architecture capability filtering (`unsupported` vs. false `passed`), `merge_base` drift detection against `main`, and separation of mandatory blocking gates from deferred `--fast` checks.

---

## 2. Academic Literature & Comparative CI / Build Systems

1. **Safe Regression Test Selection (Safe-RTS)** — Rothermel & Harrold (*ACM TOSEM*, 1997); Gligoric et al., *Ekstazi* (*ISSTA*, 2015); Legunsen et al., *STARTS* (*ASE*, 2016); Shi et al. (*ESEC/FSE*, 2019).
2. **Test Prioritization & Predictive Test Selection Tradeoffs** — Smith (*Naval Research Logistics Quarterly*, 1956); Machalica et al. (*ICSE-SEIP*, 2019); Elsner et al. (*ISSTA*, 2021).
3. **Verifying Traces & Build Algebra** — Mokhov, Mitchell & Peyton Jones, *Build Systems à la Carte* (*ICFP*, 2018 / *JFP*, 2020).
4. **Differential Flaky-Test Detection** — Bell et al., *DeFlaker* (*ICSE*, 2018); Wilson (*JASA*, 1927).
5. **Comparative CI & Build Landscape**: Positioned relative to container-based local runners (`act`, `Dagger`), daemon-backed hermetic build systems (`Bazel`, `Buck2`, `Pants`, `Nix`), JS-centric monorepo runners (`Nx`, `Turborepo`), and merge-queue verification systems (`Zuul`, `Bors`, `Mergify`).
