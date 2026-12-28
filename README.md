# adaptive-local-ci (`lci`)

[English](#english) | [日本語](#日本語)

---

## English

`adaptive-local-ci` (`lci`) is a local CI engine compiled to a single ISO C11 binary with zero background daemons and zero external runtime dependencies.
By safely selecting and running only the verifications affected by your changes, it reduces verification latency and compute overhead for both human developers and high-concurrency AI coding agents working across multiple `git worktree` checkouts.

### What It Does

`lci` treats two engineering requirements as co-equal priorities: an ultra-lightweight single-binary local execution engine, and adaptive verification selection driven by change deltas, dependency graphs, execution history, and verified caching.

- Runs completely standalone with zero background daemons, zero external databases, zero mandatory runtime LLMs, and zero required network access.
- Detects changes via direct `.git/index` reading and SHA-256 content verification (never skipping based on modification timestamps alone), then computes transitive dependency closure to determine the affected scope.
- Prioritizes failure-prone checks using historical failure rates and execution times, while avoiding redundant runs with a 12-component SHA-256 verifying-trace cache covering sources, lockfiles, configs, commands, toolchains, and allowlisted environment inputs.
- Supports concurrent runs across multiple `git worktree` checkouts using lock-free append-only history segments, alongside quota-bounded cache and journal garbage collection (GC).

Benchmarks on Windows x64 ([BENCHMARK_RESULTS.md](docs/BENCHMARK_RESULTS.md)) confirm that all configured resource budgets are met:

| Metric | Target Budget | Measured (Windows x64) |
|---|---:|---:|
| Distribution Binary Size | `<= 10.0 MB` | **334.5 KB** (`0.327 MB`) |
| CLI Startup Time (P50) | `<= 20.0 ms` | **11.44 ms** |
| No-Change Plan Generation (`small` / `medium`) | `<= 50.0 ms` | **13.35 ms / 17.55 ms** |
| 10,000-File Plan Generation (`clean` / 1-file dirty) | `<= 500.0 ms` | **46.56 ms / 52.43 ms** |
| Selector Peak RAM (10,000 files) | `<= 50.0 MB` | **8.371 MB** |
| Runner Supervisor Peak RAM (`--jobs 4`) | `<= 10.0 MB` | **8.254 MB** |
| Total `.lci/` Storage After 10,000 Runs | Within quota | **197,383 bytes** (~`192.8 KiB`) |

In a 1-file edit benchmark on a 600-file, 60-module monorepo, a full suite run (60 tasks) took `1,497.29 ms` warm.
By contrast, Adaptive mode selected the 8 transitively affected tasks and completed in `324.47 ms` cold and `26.92 ms` warm (8/8 cache hits, ~`55.6x` faster).
On the same 1-file edit, a static path filter selected only 1 task and missed 7 transitively dependent tasks.

### Installation

Building requires only a standard ISO C11 compiler (`gcc`, `clang`, or `zig cc`) and Git, with zero external libraries (Python 3 is only needed if you use the helper build script).

```bash
git clone https://github.com/RNA4219/adaptive-local-ci.git
cd adaptive-local-ci

# Build with Make (Linux / macOS / Windows w64devkit)
make

# Or build with the cross-platform helper script
python scripts/build.py

# Verify the compiled binary (bin/lci or bin/lci.exe)
./bin/lci --version
```

### Usage

From the root of a target repository, inspect project structure and generate configuration first, review the plan without running project commands, and then run verifications.

```bash
# 1. Inspect languages, workspace modules, and current Git delta (0 project commands executed)
lci inspect

# 2. Generate deterministic lci.json configuration (add --trust to authorize local task execution)
lci init --trust

# 3. Check engine health, host CPU/RAM/Disk budgets, and .lci/ integrity
lci doctor

# 4. Generate a plan only (strictly never executes target project commands)
lci plan --adaptive
lci plan --adaptive --json

# 5. Run only the affected verifications in default Adaptive mode
#    Optional: add --sub-package (narrow pure test-file edits) or --trace-deps (capture runtime file reads)
lci run --adaptive
lci run --adaptive --sub-package
lci run --adaptive --trace-deps

# 6. Inspect selection rationale, export DAG, query history, and manage cache/GC
lci explain
lci graph --format dot
lci history --flaky-only
lci cache stats
lci cache verify --repair
lci cache gc --max-cache-mb 64
```

`lci` provides five execution modes spanning rapid inner-loop checks through full baseline audits:

| Mode | Command | Executes Project Commands? | Purpose & Guarantee Behavior |
|---|---|---|---|
| **Plan Only** | `lci plan --adaptive` | No | Outputs selected/omitted tasks, 8-field omission audit records, DAG edges, and estimated costs only. |
| **Fast** | `lci run --fast` | Yes | Prioritizes directly affected low-cost checks; marks `fast_partial_only` if heavier quality gates such as integration or E2E tests are deferred. |
| **Adaptive (Default)** | `lci run --adaptive` | Yes | Combines dependency closure, historical failure priority, verifying-trace cache, and Evidence Gate. |
| **Full** | `lci run --full` | Yes | Disables selection pruning and cache skips to run all host-supported checks. |
| **Audit** | `lci run --audit` | Yes | Disables cache reuse and compares Adaptive selection against Full execution to flag misses or stale cache entries. |

Every subcommand supports `--json` to emit structured machine-readable output (`lci.report.v1`), allowing AI agents and external scripts to integrate reliably without parsing human text.
Exit codes are deterministic: `0` (passed), `1` (verification failed or timed out), `2` (policy or audit violation), `3` (safely halted due to untrusted repository, disk budget shortage, or DAG cycle), `4` (source mutated during execution or `main` `merge_base` drift detected), and `5` (CLI usage or configuration error).
In repositories without explicit `--trust`, `lci` halts with exit code `3` before executing any task command, allowing safe inspection and planning even on untrusted checkouts.

### How It Works

`lci` packs 11 logical modules plus a shared Core Base into 8 ISO C11 source files (`src/*.c`) and 1 header (`include/lci.h`), compiled into a single binary.

| Module | Source File | Responsibility |
|---|---|---|
| Core Base | `src/core_base.c` | Shared SHA-256, CRC32, JSON parsing/serialization, path normalization, and OS utilities. |
| 1. Project Analyzer | `src/project_analyzer.c` | Deterministic manifest and workspace discovery (`C/C++`, `Go`, `Rust`, `Zig`, `Python`, `TS/JS`, `.NET`, `JVM`, polyglot monorepos). |
| 2. Change Detector | `src/change_detector.c` | Direct `.git/index` reading, Git diff parsing, and SHA-256 content verification to classify changes and `merge_base` updates. |
| 3. Impact Analyzer / 4. Selector | `src/impact_and_selector.c` | Conservative escalation by dependency confidence (`known`/`estimated`/`unknown`), 9 selectable strategies, and failure-density priority scoring. |
| 5. DAG Planner / 6. Resource-aware Scheduler | `src/dag_and_scheduler.c` | Cycle detection, critical-path calculation, and execution control under CPU/RAM/free-disk budgets and exclusive resource locks. |
| 7. Runner | `src/runner.c` | Clean process-tree termination via Win32 Job Objects / POSIX process groups, `16 KiB` bounded log rings, and pre/post-run SHA-256 verification. |
| 8. Listener / 9. Journal / 10. Cache | `src/journal_and_cache.c` | CRC32-sealed append-only segments (`.jseg`), lazy rollup, flaky candidate detection, secret-redacted 12-component cache (`.vrc`), and cost-weighted LRU GC. |
| 11. Evidence Gate / CLI | `src/cli_main.c` | 9-state verification verdicts, 8-field omission audit records, exit-code control, and human/JSON reporting. |

The Evidence Gate classifies every task into one of 9 canonical states (`passed`, `cached`, `skipped`, `failed`, `timed_out`, `cancelled`, `blocked`, `unsupported`, `unknown`) and attaches an 8-field audit record whenever a task is omitted or served from cache.
If source files are modified while a run is in progress (TOCTOU), pre/post-run SHA-256 verification detects the mutation, downgrades affected results to `unknown`, aborts cache persistence, and returns exit code `4`.
At the same time, a local CI pass never replaces remote multi-OS matrix CI, post-merge semantic verification across concurrent branches, production release safety, or a universal proof of zero escapes in the presence of undeclared dynamic dependencies or incomplete test suites.
Full design rationales, language selection benchmarks, caching/journal policies, and theoretical limitations are documented in the repository specifications:

| Document | Contents |
|---|---|
| [ARCHITECTURE.md](docs/ARCHITECTURE.md) | 11-module single-binary architecture and multi-worktree concurrency topology |
| [LANGUAGE_SELECTION.md](docs/LANGUAGE_SELECTION.md) | Empirical 7-language / 8-configuration PoC benchmarks and multi-criteria selection |
| [DESIGN_DECISIONS.md](docs/DESIGN_DECISIONS.md) | Architecture Decision Records (`ADR-001`..`ADR-006`) |
| [REFERENCES.md](docs/REFERENCES.md) | Primary source synthesis (Anthropic TIA, Anthropic Scion, Meltype, 26 comparative systems) |
| [OPTIMIZATION_MODEL.md](docs/OPTIMIZATION_MODEL.md) | Constrained multi-objective model and self-lightweight short-circuit conditions |
| [RESOURCE_BUDGET.md](docs/RESOURCE_BUDGET.md) | Resource budgets, 5-category accounting across engine/target/history/cache, and 10,000-run bounds |
| [GUARANTEE_BOUNDARIES.md](docs/GUARANTEE_BOUNDARIES.md) | 9-state Evidence Gate taxonomy, TOCTOU detection, and explicit non-guarantees |
| [INTERFACE_CONTRACTS.md](docs/INTERFACE_CONTRACTS.md) | Complete CLI surface, exit codes, `lci.json` schema, and `lci.report.v1` JSON contract |
| [CACHE_POLICY.md](docs/CACHE_POLICY.md) | 12-component verifying-trace cache, secret redaction, and cost-weighted LRU GC |
| [JOURNAL_POLICY.md](docs/JOURNAL_POLICY.md) | Append-only segment WAL, lazy rollup, history freshness, and flaky test governance |
| [BENCHMARK_RESULTS.md](docs/BENCHMARK_RESULTS.md) | Empirical resource budget, selection ablation, and 10,000-run stability report |
| [LIMITATIONS.md](docs/LIMITATIONS.md) | Static-analysis bounds, OS enforcement differences, and test-oracle ceilings |
| [ROADMAP.md](docs/ROADMAP.md) | Planned future extensions |

### License

This software is released under the MIT License (see [LICENSE](LICENSE) for full text).

---

## 日本語

adaptive-local-ci（lci）は、常駐プロセスや外部ランタイムを必要としない単一のISO C11バイナリで動作するローカルCIエンジンです。
変更に影響する検証対象のみを安全に選択して実行することで、人間の開発者と複数のgit worktreeで並行稼働するAIコーディングエージェントの双方において、検証の待ち時間と計算資源の消費を抑制します。

### 何ができるか

lciは、単一バイナリの超軽量なローカル実行基盤と、変更差分・依存関係・履歴・キャッシュを組み合わせた適応的な検証選択の2点を同格の要件として設計しています。

- 常駐プロセス、外部データベース、実行時LLM、外部ネットワークを一切必要とせず、単体で完結して動作します。
- .git/indexの直接読み取りとSHA-256による内容照合で差分を検出し、推移的な依存関係をたどって影響範囲を確定します（更新時刻のみを根拠とした省略は行いません）。
- 過去の失敗履歴と実行時間から失敗しやすい検証を優先実行しつつ、ソース・ロックファイル・設定・コマンド・ツールチェーン等を含む12要素のSHA-256検証キャッシュで重複実行を回避します。
- 複数のgit worktreeから同時に起動してもロック競合を起こさない追記セグメント方式の履歴共有と、上限付きのキャッシュおよび履歴の自動回収（GC）を備えています。

Windows x64環境でのベンチマーク（[BENCHMARK_RESULTS.md](docs/BENCHMARK_RESULTS.md)）では、設定したすべての資源予算を満たす実測値を確認しています。

| 指標 | 設計上限 | 実測値（Windows x64） |
|---|---:|---:|
| 配布バイナリ容量 | 10.0 MB 以下 | **334.5 KB**（0.327 MB） |
| CLI 起動時間（P50） | 20.0 ms 以下 | **11.44 ms** |
| 変更なし計画生成（small / medium） | 50.0 ms 以下 | **13.35 ms / 17.55 ms** |
| 10,000 ファイル計画生成（clean / 1 ファイル変更） | 500.0 ms 以下 | **46.56 ms / 52.43 ms** |
| Selector 最大 RAM（10,000 ファイル） | 50.0 MB 以下 | **8.371 MB** |
| Runner 監督プロセス最大 RAM（`--jobs 4`） | 10.0 MB 以下 | **8.254 MB** |
| 10,000 回累積実行後の `.lci/` 総容量 | 容量上限内 | **197,383 bytes**（約 192.8 KiB） |

600ファイル・60モジュールの中規模モノレポで1ファイルを変更した検証では、全件実行（60タスク）がウォーム時に1,497.29 msを要しました。
これに対しAdaptiveモードは推移的影響を含む8タスクを選択し、コールド時324.47 ms、ウォーム時26.92 ms（8件キャッシュ一致、約55.6倍高速）で完了しました。
一方、同じ1ファイル変更に対して静的パスフィルターは1タスクのみを選択し、推移的に依存する7タスクを見逃しました。

### 導入方法

ビルドに必要な前提環境は標準のISO C11コンパイラ（gcc、clang、またはzig cc）とGitのみで、外部ライブラリは不要です（補助スクリプトを使う場合のみPython 3を使用します）。

```bash
git clone https://github.com/RNA4219/adaptive-local-ci.git
cd adaptive-local-ci

# Make を使用してビルド（Linux / macOS / Windows w64devkit）
make

# またはクロスプラットフォーム補助スクリプトでビルド
python scripts/build.py

# ビルド済みバイナリ（bin/lci または bin/lci.exe）の動作確認
./bin/lci --version
```

### 使用方法

対象リポジトリのルートで、まず構造確認と設定生成を行い、計画のみを確認したうえで検証を実行します。

```bash
# 1. 言語・ワークスペース・現在の Git 差分を解析（コマンドは未実行）
lci inspect

# 2. 決定論的な設定ファイル lci.json を生成（--trust でローカル実行を許可）
lci init --trust

# 3. エンジン健全性・CPU/RAM/ディスク予算・.lci/ 整合性を確認
lci doctor

# 4. 計画のみ生成（対象プロジェクトのコマンドを一切実行しません）
lci plan --adaptive
lci plan --adaptive --json

# 5. 既定の Adaptive モードで必要な検証だけを実行
#    任意: --sub-package（テスト変更時の関数・ファイル絞り込み）、--trace-deps（動的ファイル参照の記録）
lci run --adaptive
lci run --adaptive --sub-package
lci run --adaptive --trace-deps

# 6. 選択・省略の根拠確認、DAG 出力、履歴・キャッシュ管理
lci explain
lci graph --format dot
lci history --flaky-only
lci cache stats
lci cache verify --repair
lci cache gc --max-cache-mb 64
```

lciは開発中の高速確認から定期監査まで目的に応じて選択する5つの実行モードを備えています。

| モード | コマンド | 対象コマンド実行 | 用途と保証上の扱い |
|---|---|---|---|
| **Plan Only** | `lci plan --adaptive` | しない | 選択・省略タスク、8項目監査記録、DAG、推定コストのみを出力します。 |
| **Fast** | `lci run --fast` | する | 直接影響する低コスト検証を優先します。統合テストや E2E テストなどの重い品質ゲートを先送りした場合は `fast_partial_only` を記録します。 |
| **Adaptive（既定）** | `lci run --adaptive` | する | 依存閉包・履歴優先順位・検証キャッシュ・Evidence Gate を統合して実行します。 |
| **Full** | `lci run --full` | する | 選択省略とキャッシュ再利用を無効化し、対応する全検証を実行します。 |
| **Audit** | `lci run --audit` | する | キャッシュを無効化して Adaptive 選択と Full 実行を比較し、見逃しやキャッシュ不整合を検出します。 |

すべてのサブコマンドは--jsonオプションで機械向けのJSON（lci.report.v1）を出力するため、AIエージェントや外部スクリプトから安定して連携できます。
終了コードは0（合格）・1（検証失敗）・2（ポリシー/監査違反）・3（未信頼または容量不足による停止）・4（実行中のソース変更検知またはmainブランチとのマージベース更新検知）・5（引数/設定誤り）で確定します。
明示的に--trustを付与していないリポジトリでは検証コマンドを実行せずに終了コード3で停止するため、未知のリポジトリでも安全に構造確認と計画生成を実行することができます。

### 仕組み

lciは、プロジェクト解析から保証判定までの11の論理モジュールと共通基盤（Core Base）を8つのC11ソースファイル（src/*.c）と1つのヘッダ（include/lci.h）に収め、単一バイナリとしてビルドします。

| モジュール | ソースファイル | 主な責務 |
|---|---|---|
| Core Base（共通基盤） | `src/core_base.c` | SHA-256、CRC32、JSON 読み書き、パス正規化、OS 共通処理を提供します。 |
| 1. Project Analyzer | `src/project_analyzer.c` | 言語・ワークスペース・ビルド設定を決定論的に解析します（C/C++、Go、Rust、Zig、Python、TS/JS、.NET、JVM、混在モノレポ）。 |
| 2. Change Detector | `src/change_detector.c` | `.git/index` 直接読み取り、Git 差分解析、SHA-256 内容照合により変更種別とマージベース（`merge_base`）更新を検出します。 |
| 3. Impact Analyzer / 4. Selector | `src/impact_and_selector.c` | 依存信頼度（`known`/`estimated`/`unknown`）に応じた保守的拡張、9種の選択戦略、失敗密度優先順位付けを実行します。 |
| 5. DAG Planner / 6. Resource-aware Scheduler | `src/dag_and_scheduler.c` | 循環依存検出、クリティカルパス計算、CPU/RAM/空きディスク予算と排他資源に基づく実行制御を行います。 |
| 7. Runner | `src/runner.c` | Win32 Job Object / POSIX プロセスグループによる子プロセス木終了、`16 KiB` ログリング、実行前後 SHA-256 照合を担います。 |
| 8. Listener / 9. Journal / 10. Cache | `src/journal_and_cache.c` | CRC32 付き追記セグメント（`.jseg`）、遅延集約、Flaky 候補検出、秘密情報除外付き12要素キャッシュ（`.vrc`）、LRU GC を担います。 |
| 11. Evidence Gate / CLI | `src/cli_main.c` | 9状態の検証判定、8項目の省略監査記録、終了コード制御、人間向けおよび JSON 出力を統合します。 |

Evidence Gateはすべてのタスクをpassed・cached・skipped・failed・timed_out・cancelled・blocked・unsupported・unknownの9状態に区別し、省略やキャッシュ再利用には8項目の監査記録を付与します。
さらに、実行中にソースファイルが書き換えられた場合（TOCTOU）は実行前後のSHA-256照合で検知し、結果をunknownへ降格して終了コード4を返します。
一方で、ローカルCIの合格は、リモート多OSマトリクスCIの合格、並行ブランチ統合後の意味的整合性、本番環境でのリリース安全性、および未知の動的依存やテスト不足を含む見逃しゼロの一般的証明を代替しません。
設計判断、言語選定の実測比較、キャッシュ・履歴ポリシー、および理論上の限界の詳細は、リポジトリ内の各仕様書に記載しています。

| ドキュメント | 内容 |
|---|---|
| [ARCHITECTURE.md](docs/ARCHITECTURE.md) | 11モジュール構成と複数 worktree 並行実行トポロジ |
| [LANGUAGE_SELECTION.md](docs/LANGUAGE_SELECTION.md) | 7言語・8構成 PoC の実測比較と多基準選定記録 |
| [DESIGN_DECISIONS.md](docs/DESIGN_DECISIONS.md) | アーキテクチャ決定記録（ADR-001〜006） |
| [REFERENCES.md](docs/REFERENCES.md) | 一次資料（Anthropic TIA・Scion・Meltype・比較対象26システム等）の設計原理整理 |
| [OPTIMIZATION_MODEL.md](docs/OPTIMIZATION_MODEL.md) | 制約付き多目的最適化モデルと軽量短絡条件 |
| [RESOURCE_BUDGET.md](docs/RESOURCE_BUDGET.md) | 資源予算、エンジン・対象プロジェクト・履歴などの5区分別の資源集計、10,000回ライフサイクル制約 |
| [GUARANTEE_BOUNDARIES.md](docs/GUARANTEE_BOUNDARIES.md) | 9状態 Evidence Gate、TOCTOU 検知、明示的非保証 |
| [INTERFACE_CONTRACTS.md](docs/INTERFACE_CONTRACTS.md) | 全 CLI コマンド、終了コード、`lci.json` と `lci.report.v1` 契約 |
| [CACHE_POLICY.md](docs/CACHE_POLICY.md) | 12要素検証キャッシュ、秘密保護、コスト重み付き LRU GC |
| [JOURNAL_POLICY.md](docs/JOURNAL_POLICY.md) | 追記セグメント WAL、遅延集約、履歴鮮度と Flaky 判定 |
| [BENCHMARK_RESULTS.md](docs/BENCHMARK_RESULTS.md) | 資源予算・選択アブレーション・10,000回安定性の実測報告 |
| [LIMITATIONS.md](docs/LIMITATIONS.md) | 静的解析の限界、OS 間制御差、オラクル上限 |
| [ROADMAP.md](docs/ROADMAP.md) | 今後の拡張計画 |

### ライセンス

本ソフトウェアはMIT Licenseの下で公開しています（全文は[LICENSE](LICENSE)を参照してください）。
