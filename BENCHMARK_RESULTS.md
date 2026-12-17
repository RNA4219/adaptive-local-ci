# Empirical Resource, Selection Ablation & Lifecycle Benchmark Report (`BENCHMARK_RESULTS.md`)

- **Generated At (UTC)**: `2026-12-17T18:13:46.565806+00:00`
- **Host Platform**: `win32`

---

## 1. Ultra-Lightweight Resource Budget Verification

| Budget Metric | Target Ceiling | Measured `lci` Value | Verdict |
|---|---:|---:|---|
| Distribution Binary Size | `<= 10.0 MB` (`10,240 KB`) | **`301.0 KB`** (`0.294 MB`) | **PASS** |
| CLI Startup Time (P50) | `<= 20.0 ms` | **`10.15 ms`** | **PASS** |
| Selector Peak RAM (10,000-File Repo) | `<= 50.0 MB` | **`8.504 MB`** | **PASS** |
| Runner Supervisor Peak RAM (`--jobs 4`) | `<= 10.0 MB` | **`8.508 MB`** | **PASS** |
| No-Change Plan Generation (`small` / `medium`) | `<= 50.0 ms` | **`15.146 ms` / `20.38 ms`** | **PASS** |
| 10,000-File Plan Generation (Clean / 1-File Dirty) | `<= 500.0 ms` | **`50.335 ms` / `53.397 ms`** | **PASS** |

---

## 2. Selection & Caching Ablation (`medium` 600-File / 60-Module Monorepo)

| Configuration | Selected Tasks | Cold Wall (ms) | Warm Wall (ms) | Warm Cached Hits | Supervisor Peak RAM (MB) |
|---|---:|---:|---:|---:|---:|
| **Full Suite (--full)** | 60 | 2256.961 | 1248.554 | 0 | 6.926 |
| **Static Path Filter (--strategy path_filter)** | 1 | 178.982 | 111.498 | 0 | 6.008 |
| **Safe-RTS + History (--no-cache)** | 8 | 458.004 | 220.971 | 0 | 6.617 |
| **Full Adaptive lci (--adaptive)** | 8 | 295.875 | 31.752 | 8 | 6.633 |

---

## 3. Bounded `.lci/` State Stability Across 10,000 Runs

| Cumulative Runs | Process Peak RAM (MB) | Cache Bytes | Journal Bytes | Total `.lci/` Bytes |
|---:|---:|---:|---:|---:|
| **10** | 5.27 | 2340 | 927 | **3267** |
| **100** | 5.27 | 23400 | 6959 | **30359** |
| **1000** | 5.949 | 59904 | 67261 | **127165** |
| **10000** | 7.969 | 59904 | 137479 | **197383** |
