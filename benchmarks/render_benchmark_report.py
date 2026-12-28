#!/usr/bin/env python3
"""Render `docs/BENCHMARK_RESULTS.md` strictly from measured benchmark JSON (never silently passing missing fields)."""
from __future__ import annotations

import argparse
import json
import pathlib
from typing import Any

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]


def _is_num(val: Any) -> bool:
    return isinstance(val, (int, float)) and not isinstance(val, bool)


def _verdict_le(val: Any, ceiling: float) -> str:
    if not _is_num(val):
        return "**MISSING**"
    return "**PASS**" if float(val) <= ceiling else "**FAIL**"


def _verdict_pair_le(v1: Any, v2: Any, ceiling: float) -> str:
    if not (_is_num(v1) and _is_num(v2)):
        return "**MISSING**"
    return "**PASS**" if (float(v1) <= ceiling and float(v2) <= ceiling) else "**FAIL**"


def _fmt(val: Any, suffix: str = "") -> str:
    if not _is_num(val):
        return "MISSING"
    return f"{val}{suffix}"


def render_report(input_json: pathlib.Path, out_md: pathlib.Path) -> None:
    if not input_json.exists():
        raise FileNotFoundError(f"Benchmark JSON missing: {input_json}")
    d = json.loads(input_json.read_text(encoding="utf-8"))

    bin_kb = d.get("binary_size_kb")
    bin_mb = round(float(bin_kb) / 1024.0, 3) if _is_num(bin_kb) else None
    startup_ms = d.get("cli_startup_p50_ms")
    sel_ram = d.get("selector_10k_peak_ram_mb")
    run_ram = d.get("runner_10k_peak_ram_mb")
    nc_sm = d.get("no_change_plan_small_p50_ms")
    nc_md = d.get("no_change_plan_medium_p50_ms")
    p10k_clean = d.get("plan_10k_clean_p50_ms")
    p10k_dirty = d.get("plan_10k_dirty_p50_ms")

    lines = [
        "# Empirical Resource, Selection Ablation & Lifecycle Benchmark Report (`BENCHMARK_RESULTS.md`)",
        "",
        f"- **Generated At (UTC)**: `{d.get('generated_at', 'UNKNOWN')}`",
        f"- **Host Platform**: `{d.get('platform', 'UNKNOWN')}`",
        "",
        "---",
        "",
        "## 1. Ultra-Lightweight Resource Budget Verification",
        "",
        "| Budget Metric | Target Ceiling | Measured `lci` Value | Verdict |",
        "|---|---:|---:|---|",
        f"| Distribution Binary Size | `<= 10.0 MB` (`10,240 KB`) | **`{_fmt(bin_kb, ' KB')}`** (`{_fmt(bin_mb, ' MB')}`) | {_verdict_le(bin_kb, 10240.0)} |",
        f"| CLI Startup Time (P50) | `<= 20.0 ms` | **`{_fmt(startup_ms, ' ms')}`** | {_verdict_le(startup_ms, 20.0)} |",
        f"| Selector Peak RAM (10,000-File Repo) | `<= 50.0 MB` | **`{_fmt(sel_ram, ' MB')}`** | {_verdict_le(sel_ram, 50.0)} |",
        f"| Runner Supervisor Peak RAM (`--jobs 4`) | `<= 10.0 MB` | **`{_fmt(run_ram, ' MB')}`** | {_verdict_le(run_ram, 10.0)} |",
        f"| No-Change Plan Generation (`small` / `medium`) | `<= 50.0 ms` | **`{_fmt(nc_sm, ' ms')}` / `{_fmt(nc_md, ' ms')}`** | {_verdict_pair_le(nc_sm, nc_md, 50.0)} |",
        f"| 10,000-File Plan Generation (Clean / 1-File Dirty) | `<= 500.0 ms` | **`{_fmt(p10k_clean, ' ms')}` / `{_fmt(p10k_dirty, ' ms')}`** | {_verdict_pair_le(p10k_clean, p10k_dirty, 500.0)} |",
        "",
    ]

    ab = d.get("ablation_medium_600f", {})
    if ab:
        lines.extend([
            "---",
            "",
            "## 2. Selection & Caching Ablation (`medium` 600-File / 60-Module Monorepo)",
            "",
            "| Configuration | Selected Tasks | Cold Wall (ms) | Warm Wall (ms) | Warm Cached Hits | Supervisor Peak RAM (MB) |",
            "|---|---:|---:|---:|---:|---:|",
        ])
        for row in ab.values():
            lines.append(
                f"| **{row['label']}** | {row['selected_tasks']} | {row['cold_wall_ms']} | "
                f"{row['warm_wall_ms']} | {row['warm_cached_tasks']} | {row['peak_ram_mb']} |"
            )
        lines.append("")

    lc = d.get("lifecycle_10k", {})
    if lc.get("checkpoints"):
        lines.extend([
            "---",
            "",
            "## 3. Bounded `.lci/` State Stability Across 10,000 Runs",
            "",
            "| Cumulative Runs | Process Peak RAM (MB) | Cache Bytes | Journal Bytes | Total `.lci/` Bytes |",
            "|---:|---:|---:|---:|---:|",
        ])
        for cp in lc["checkpoints"]:
            lines.append(
                f"| **{cp['runs']}** | {cp['peak_ram_mb']} | {cp['cache_bytes']} | "
                f"{cp['journal_bytes']} | **{cp['total_bytes']}** |"
            )
        lines.append("")

    out_md.write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", type=pathlib.Path, required=True)
    ap.add_argument("--out", type=pathlib.Path, default=REPO_ROOT / "docs" / "BENCHMARK_RESULTS.md")
    args = ap.parse_args()
    render_report(args.input, args.out)
    print(f"Rendered {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
