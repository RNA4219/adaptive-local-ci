# Empirical Resource, Selection Ablation & Lifecycle Benchmark Report (`BENCHMARK_RESULTS.md`)

- **Generated At (UTC)**: `2026-12-17T19:47:47.975255+00:00`
- **Host Platform**: `win32`

---

## 1. Ultra-Lightweight Resource Budget Verification

| Budget Metric | Target Ceiling | Measured `lci` Value | Verdict |
|---|---:|---:|---|
| Distribution Binary Size | `<= 10.0 MB` (`10,240 KB`) | **`334.5 KB`** (`0.327 MB`) | **PASS** |
| CLI Startup Time (P50) | `<= 20.0 ms` | **`11.44 ms`** | **PASS** |
| Selector Peak RAM (10,000-File Repo) | `<= 50.0 MB` | **`8.371 MB`** | **PASS** |
| Runner Supervisor Peak RAM (`--jobs 4`) | `<= 10.0 MB` | **`8.254 MB`** | **PASS** |
| No-Change Plan Generation (`small` / `medium`) | `<= 50.0 ms` | **`13.345 ms` / `17.55 ms`** | **PASS** |
| 10,000-File Plan Generation (Clean / 1-File Dirty) | `<= 500.0 ms` | **`46.558 ms` / `52.428 ms`** | **PASS** |

---

## 2. Selection & Caching Ablation (`medium` 600-File / 60-Module Monorepo)

| Configuration | Selected Tasks | Cold Wall (ms) | Warm Wall (ms) | Warm Cached Hits | Supervisor Peak RAM (MB) |
|---|---:|---:|---:|---:|---:|
| **Full Suite (--full)** | 60 | 2254.777 | 1497.292 | 0 | 6.969 |
| **Static Path Filter (--strategy path_filter)** | 1 | 200.315 | 119.438 | 0 | 6.031 |
| **Safe-RTS + History (--no-cache)** | 8 | 295.205 | 211.049 | 0 | 6.773 |
| **Full Adaptive lci (--adaptive)** | 8 | 324.465 | 26.922 | 8 | 6.773 |

---

## 3. Bounded `.lci/` State Stability Across 10,000 Runs

| Cumulative Runs | Process Peak RAM (MB) | Cache Bytes | Journal Bytes | Total `.lci/` Bytes |
|---:|---:|---:|---:|---:|
| **10** | 5.309 | 2340 | 927 | **3267** |
| **100** | 5.309 | 23400 | 6959 | **30359** |
| **1000** | 5.926 | 59904 | 67261 | **127165** |
| **10000** | 7.871 | 59904 | 137479 | **197383** |
