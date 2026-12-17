# Content-Addressed Verifying-Trace Cache Policy (`CACHE_POLICY.md`)

`adaptive-local-ci` (`lci`) implements a sound, bounded, zero-duplication verification cache grounded in *Build Systems à la Carte* **Verifying Traces** and SLSA/in-toto input-digest discipline.

---

## 1. Two Strictly Separated Cache Domains

`lci` explicitly distinguishes between **Verification Result Receipts (`VRC`)** and **Build Artifact Caches (`BAC`)**:

| Cache Domain | Purpose | Storage Strategy in `lci` | Anti-Duplication Rule |
|---|---|---|---|
| **1. Verification Result Cache (`VRC`)** | Proves that a deterministic verification task (`lint`, `typecheck`, `unit`, `contract`, `dep_check`, `custom`) already passed on an identical input closure. | Stored in `.lci/cache/vrc/` (or cross-worktree `.git/lci-shared/cache/vrc/`) as compact `<2 KB` authenticated trace metadata files (`<task_hash>.vrc`). | Ultra-small (`~1–2 KB` per entry); 10,000 cached task receipts consume `< 20 MB`. |
| **2. Build Artifact Cache (`BAC`)** | Stores compiled objects / binaries produced by `build` tasks. | **Delegates to native toolchain caches first** (`zig-cache`, `GOCACHE`, `CARGO_TARGET_DIR`, `ccache`/`sccache`, `CMake` build dir). Optional `lci` lightweight output hashing verifies artifact integrity without copying multi-GB directories. | `lci` **never duplicates** `.cargo`, `target/`, `node_modules/`, or `GOCACHE` into `.lci/cache/`. Only explicitly declared small custom outputs (`<= max_cached_artifact_mb`, default `8 MB`) are optionally stored in `.lci/cache/blobs/`. |

---

## 2. Cryptographic Cache Key Input Closure (12-Component Verifying Trace)

A task $v_i$ achieves a `cached` hit **if and only if** all 12 components of its input closure match the recorded receipt digest (`SHA-256`, domain-separated with null-byte length framing so boundary-collision attacks are impossible):

1. **Direct Source & Test File Content Digests**: Exact `SHA-256` of every regular file in $v_i$'s declared/analyzed input scope (never `mtime`-only!).
2. **Transitive Internal Dependency Signatures**: Sorted `(dep_module_id, dep_tree_sha256)` pairs for all upstream internal modules in $\text{Deps}^+(v_i)$.
3. **Lockfile Digest**: `SHA-256` of applicable dependency lockfiles (`Cargo.lock`, `go.sum`, `package-lock.json`, `pnpm-lock.yaml`, `uv.lock`, `build.zig.zon`).
4. **Build Configuration Digest**: `SHA-256` of build definitions (`CMakeLists.txt`, `Cargo.toml`, `tsconfig.json`, `Makefile`, `build.zig`, `pyproject.toml`).
5. **Test Configuration Digest**: `SHA-256` of test runner configs (`pytest.ini`, `vitest.config.*`, `.golangci.yml`, etc.).
6. **Exact Execution Command & Working Subdirectory**: Canonical `argv` / shell command string + relative working directory.
7. **Toolchain Version Fingerprint**: Probed compiler/runtime version string (e.g., `gcc 14.1.0`, `go1.26.0`, `zig 0.17.1`, `rustc 1.99.0`, `Python 3.11.x`), cached per binary `(path, size, mtime_ns)` in `.lci/index/toolchains.dat` so version probing costs `0 ms` on warm runs.
8. **Host OS**: Canonical OS identifier (`windows`, `linux`, `macos`).
9. **Host CPU Architecture**: Canonical architecture (`x86_64`, `aarch64`).
10. **Allowlisted Relevant Environment Variables**: Values of declared `env_inputs` (e.g., `RUSTFLAGS`, `CGO_ENABLED`, `NODE_ENV`).
11. **Secret Fingerprinting Without Secret Leakage (Section 16 Security Rule)**:
    - **Raw secret values are NEVER written into cache keys, metadata files, logs, or JSON outputs.**
    - Any env var matching `*TOKEN*`, `*SECRET*`, `*KEY*`, `*PASSWORD*`, `*CREDENTIAL*`, or declared in `secret_env_names` is excluded by default (or, if explicitly required for cache partitioning, hashed with a local per-machine random salt as an opaque `HMAC-SHA256` tag without storing the plaintext key or value).
12. **Verification Policy & External Input Digest**: Policy schema/version hash + declared external fixture file hashes.

---

## 3. Determinism Classes & Fail-Closed Cache Bypass Rules

Not every CI task is safe to cache. Every task carries a `cache_policy` class:

| Task Class | Examples | Reuse Policy |
|---|---|---|
| **`hermetic_deterministic`** (Default for `format`, `lint`, `typecheck`, `unit`) | Static checks, pure unit suites, ABI symbol inspection | **Cacheable** when all 12 trace components match and task has `flaky_candidate == false`. |
| **`conditional_ttl`** | Dependency vulnerability advisories (`dep_check`), external schema contract checks | Cacheable only within explicit `ttl_seconds` (e.g., `3600s`) AND matching lockfile digest; expired entries force re-execution. |
| **`non_deterministic_or_external`** (Default for live `e2e`, network/DB tasks, or tasks marked `cache = false`) | Live staging E2E, hardware-in-loop, time-sensitive benchmarks, **any task currently flagged `flaky_candidate == true` in `Journal`** | **Never cached (`c_i = 0`)**. Always re-executed when selected. |
| **Unverifiable Input Closure** | Task with `impact_confidence == "unknown"` or mid-run `TOCTOU` source drift | **Fail-closed re-execution (`c_i = 0`)**; cache write suppressed on `TOCTOU` drift. |

---

## 4. Cross-Worktree Sharing & Bounded LRU/Value Eviction (`Cache GC`)

1. **Cross-Worktree Safe Sharing**:
   - When running inside a `git worktree`, `lci` locates the repository's shared Git common directory (`git rev-parse --git-common-dir` or `.git` gitdir file parsing in `<0.2 ms`) and places the content-addressed `vrc/` store under `<git_common_dir>/lci-shared/cache/` protected by short-held atomic OS file locks and atomic write-then-rename (`tmp -> final`).
   - Thus, if Agent Worktree B tests a module state already verified by Agent Worktree A (or after rebasing onto `main`), Worktree B gets an immediate cryptographic cache hit with zero duplicate execution!
2. **Cost-Weighted LRU Eviction (`lci cache gc` & High-Watermark Auto-GC)**:
   - Each cache entry stores `(size_bytes, last_hit_epoch_s, saved_wall_ms, hit_count)`.
   - When cache usage exceeds `max_cache_mb` (`64 MB` default), entries are scored by retention utility:
     $$U(e) = \frac{\log_2(1 + \text{saved\_wall\_ms}) \cdot (1 + 0.5 \cdot \text{hit\_count})}{1 + \Delta t_{\text{idle\_hours}}}$$
   - Entries with lowest $U(e)$ are evicted atomically until usage drops below `0.75 * max_cache_mb`.
   - `lci cache verify` re-validates every `.vrc` record's internal CRC32/SHA-256 integrity checksum and purges any truncated or corrupted file.
