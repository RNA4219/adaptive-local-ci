#!/usr/bin/env python3
"""Standalone reproducible resource, selection-ablation, and 10,000-run lifecycle benchmark for `lci`."""
from __future__ import annotations

import argparse
import ctypes
import datetime
import json
import os
import pathlib
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from typing import Any

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]

if os.name == "nt":
    from ctypes import wintypes

    class FILETIME(ctypes.Structure):
        _fields_ = [("dwLowDateTime", wintypes.DWORD), ("dwHighDateTime", wintypes.DWORD)]

    class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("PageFaultCount", wintypes.DWORD),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
            ("PrivateUsage", ctypes.c_size_t),
        ]

    _k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _psapi = ctypes.WinDLL("psapi", use_last_error=True)

    def _ft_ms(ft: FILETIME) -> float:
        return ((ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10_000.0


def invoke_measured(cmd: list[str], cwd: pathlib.Path, env: dict[str, str], timeout: float = 240.0) -> dict[str, Any]:
    t0 = time.perf_counter()
    proc = subprocess.Popen(cmd, cwd=str(cwd), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out_b, err_b = proc.communicate(timeout=timeout)
    wall_ms = (time.perf_counter() - t0) * 1000.0
    peak_ram_mb = 0.0
    cpu_ms = 0.0
    if os.name == "nt":
        h = wintypes.HANDLE(int(proc._handle))
        pmc = PROCESS_MEMORY_COUNTERS_EX()
        pmc.cb = ctypes.sizeof(PROCESS_MEMORY_COUNTERS_EX)
        if _psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb):
            peak_ram_mb = pmc.PeakWorkingSetSize / (1024.0 * 1024.0)
        ct, et, kt, ut = FILETIME(), FILETIME(), FILETIME(), FILETIME()
        if _k32.GetProcessTimes(h, ctypes.byref(ct), ctypes.byref(et), ctypes.byref(kt), ctypes.byref(ut)):
            cpu_ms = _ft_ms(kt) + _ft_ms(ut)
    return {
        "returncode": proc.returncode,
        "stdout": out_b.decode("utf-8", errors="replace"),
        "stderr": err_b.decode("utf-8", errors="replace"),
        "wall_ms": round(wall_ms, 3),
        "cpu_ms": round(cpu_ms, 3),
        "peak_ram_mb": round(peak_ram_mb, 3),
    }


def percentile(vals: list[float], q: float) -> float:
    if not vals:
        return 0.0
    s = sorted(vals)
    idx = min(len(s) - 1, max(0, int(round((len(s) - 1) * q))))
    return round(s[idx], 3)


def create_synthetic_monorepo(root: pathlib.Path, num_modules: int, files_per_module: int) -> dict[str, Any]:
    root.mkdir(parents=True, exist_ok=True)
    py = sys.executable.replace("\\", "/")
    (root / ".gitignore").write_text(".lci/\n__pycache__/\n", encoding="utf-8")
    runner_py = root / "scripts" / "check_mod.py"
    runner_py.parent.mkdir(parents=True, exist_ok=True)
    runner_py.write_text("import sys\nsys.exit(0)\n", encoding="utf-8")

    modules = []
    tasks = []
    for m in range(num_modules):
        mid = f"m{m:03d}"
        mdir = root / "modules" / mid
        mdir.mkdir(parents=True, exist_ok=True)
        for f in range(files_per_module):
            (mdir / f"f_{f:02d}.py").write_text(f"VAL_{m}_{f} = {m + f}\n", encoding="utf-8")
        deps = [f"m{m - 1:03d}"] if (m > 0 and m % 10 != 0) else []
        modules.append({"id": mid, "path": f"modules/{mid}", "language": "python", "deps": deps, "dep_confidence": "known"})
        tasks.append({
            "id": f"{mid}:unit",
            "module": mid,
            "category": "unit",
            "command": f'"{py}" scripts/check_mod.py {mid}',
            "mandatory": True,
            "tier": 1,
            "cache_policy": "hermetic_deterministic",
            "est_ms": 25,
            "est_ram_mb": 24,
        })
    cfg = {
        "schema_version": 1,
        "project_name": f"bench-{num_modules}m",
        "trusted": True,
        "modules": modules,
        "tasks": tasks,
    }
    (root / "lci.json").write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
    for g in (["init", "-b", "main"], ["config", "user.name", "Bench"], ["config", "user.email", "bench@example.com"], ["config", "core.autocrlf", "false"], ["add", "-A"], ["commit", "-q", "-m", "init"]):
        subprocess.run(["git", *g], cwd=str(root), check=True, capture_output=True)
    total_files = int(len(subprocess.check_output(["git", "ls-files"], cwd=str(root), text=True).splitlines()))
    return {"files": total_files, "modules": num_modules, "tasks": len(tasks)}


def run_benchmark(lci_bin: pathlib.Path) -> dict[str, Any]:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["PATH"] = str(pathlib.Path(sys.executable).parent) + os.pathsep + env.get("PATH", "")

    startup_samples = [invoke_measured([str(lci_bin), "--version"], cwd=REPO_ROOT, env=env)["wall_ms"] for _ in range(25)]

    with tempfile.TemporaryDirectory(prefix="lci_oss_bench_") as tmp:
        base = pathlib.Path(tmp)
        meta_small = create_synthetic_monorepo(base / "small", 4, 6)       # 27 tracked files
        meta_med = create_synthetic_monorepo(base / "medium", 60, 10)    # 603 tracked files
        meta_large = create_synthetic_monorepo(base / "large", 500, 20)  # 10,003 tracked files

        # Warm index once, then measure steady-state no-change plan
        for name in ("small", "medium", "large"):
            invoke_measured([str(lci_bin), "plan", "--adaptive", "--json"], cwd=base / name, env=env)

        sm_nc = [invoke_measured([str(lci_bin), "plan", "--adaptive", "--json"], cwd=base / "small", env=env)["wall_ms"] for _ in range(15)]
        md_nc = [invoke_measured([str(lci_bin), "plan", "--adaptive", "--json"], cwd=base / "medium", env=env)["wall_ms"] for _ in range(15)]
        lg_nc_runs = [invoke_measured([str(lci_bin), "plan", "--adaptive", "--json"], cwd=base / "large", env=env) for _ in range(10)]

        # 1-file edit in 10,000-file repository
        leaf = base / "large" / "modules" / "m225" / "f_00.py"
        leaf.write_text(leaf.read_text(encoding="utf-8") + "# modified\n", encoding="utf-8")
        lg_dirty_runs = [invoke_measured([str(lci_bin), "plan", "--adaptive", "--json"], cwd=base / "large", env=env) for _ in range(10)]
        lg_exec = invoke_measured([str(lci_bin), "run", "--adaptive", "--jobs", "4", "--json"], cwd=base / "large", env=env)

        # 10,000-run bounded storage lifecycle benchmark
        lc_run = invoke_measured([str(lci_bin), "benchmark", "--iterations", "10", "--lifecycle-runs", "10000", "--json"], cwd=base / "small", env=env)
        lc_doc = json.loads(lc_run["stdout"]).get("benchmark", {})

        # Strategy ablation on medium 600-file monorepo (1 leaf chain edit + 1 warm rerun)
        m_edit = base / "medium" / "modules" / "m012" / "f_00.py"
        m_edit.write_text(m_edit.read_text(encoding="utf-8") + "# chain edit\n", encoding="utf-8")
        ablation = {}
        for cid, label, args in [
            ("full_suite", "Full Suite (--full)", ["run", "--full", "--jobs", "8", "--json"]),
            ("path_filter", "Static Path Filter (--strategy path_filter)", ["run", "--strategy", "path_filter", "--no-cache", "--jobs", "8", "--json"]),
            ("safe_rts_nocache", "Safe-RTS + History (--no-cache)", ["run", "--strategy", "safe_rts_history", "--no-cache", "--jobs", "8", "--json"]),
            ("adaptive_cached", "Full Adaptive lci (--adaptive)", ["run", "--adaptive", "--jobs", "8", "--json"]),
        ]:
            shutil.rmtree(base / "medium" / ".lci", ignore_errors=True)
            shutil.rmtree(base / "medium" / ".git" / "lci-shared", ignore_errors=True)
            cold = invoke_measured([str(lci_bin), *args], cwd=base / "medium", env=env)
            warm = invoke_measured([str(lci_bin), *args], cwd=base / "medium", env=env)
            cdoc = json.loads(cold["stdout"])
            wdoc = json.loads(warm["stdout"])
            ablation[cid] = {
                "label": label,
                "selected_tasks": len(cdoc["plan_and_results"]["selected_tasks"]),
                "cold_wall_ms": cold["wall_ms"],
                "warm_wall_ms": warm["wall_ms"],
                "warm_cached_tasks": sum(1 for t in wdoc["plan_and_results"]["selected_tasks"] if t["status"] == "cached"),
                "peak_ram_mb": max(cold["peak_ram_mb"], warm["peak_ram_mb"]),
            }

    selector_peak = max([r["peak_ram_mb"] for r in lg_nc_runs + lg_dirty_runs] or [0.0])
    return {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "platform": sys.platform,
        "binary_size_kb": round(lci_bin.stat().st_size / 1024.0, 2),
        "cli_startup_p50_ms": percentile(startup_samples, 0.50),
        "cli_startup_p95_ms": percentile(startup_samples, 0.95),
        "no_change_plan_small_p50_ms": percentile(sm_nc, 0.50),
        "no_change_plan_medium_p50_ms": percentile(md_nc, 0.50),
        "plan_10k_clean_p50_ms": percentile([r["wall_ms"] for r in lg_nc_runs], 0.50),
        "plan_10k_dirty_p50_ms": percentile([r["wall_ms"] for r in lg_dirty_runs], 0.50),
        "selector_10k_peak_ram_mb": round(selector_peak, 3),
        "runner_10k_peak_ram_mb": lg_exec["peak_ram_mb"],
        "corpora": {"small": meta_small, "medium": meta_med, "large": meta_large},
        "ablation_medium_600f": ablation,
        "lifecycle_10k": {
            "total_wall_ms": lc_doc.get("lifecycle_wall_ms"),
            "checkpoints": lc_doc.get("lifecycle_checkpoints", []),
        },
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    default_bin = REPO_ROOT / "bin" / ("lci.exe" if os.name == "nt" else "lci")
    ap.add_argument("--lci-bin", type=pathlib.Path, default=default_bin)
    ap.add_argument("--out", type=pathlib.Path, required=True)
    args = ap.parse_args()
    res = run_benchmark(args.lci_bin.resolve())
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(res, indent=2) + "\n", encoding="utf-8")
    print(f"Saved benchmark report JSON to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
