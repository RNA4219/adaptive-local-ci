from __future__ import annotations

import pathlib
import subprocess
import sys
import threading
import time

from conftest import init_git_repo, make_tool_env, run_lci


def _base_cfg(tasks: list[dict], *, trusted: bool = True, min_free_disk_mb: int = 64) -> dict:
    return {
        "schema_version": 1,
        "project_name": "fault-sec-test",
        "trusted": trusted,
        "budgets": {
            "max_parallel_jobs": 2,
            "max_ram_mb": 2048,
            "min_free_disk_mb": min_free_disk_mb,
            "max_cache_mb": 16,
            "max_journal_mb": 8,
            "default_timeout_ms": 10000,
        },
        "global_invalidate_paths": ["lci.json"],
        "modules": [
            {
                "id": "core",
                "path": "core",
                "language": "python",
                "deps": [],
                "dep_confidence": "known",
                "lockfiles": [],
                "build_files": [],
            }
        ],
        "tasks": tasks,
    }


def test_truncated_jseg_crash_recovery(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    cfg = _base_cfg([
        {
            "id": "core:unit",
            "module": "core",
            "category": "unit",
            "command": f'"{py}" -c "print(\'ok\')"',
            "workdir": ".",
            "deps": [],
            "mandatory": True,
            "tier": 1,
            "cache_policy": "hermetic_deterministic",
            "supported_os": ["windows", "linux", "macos"],
            "est_ms": 20,
            "est_ram_mb": 32,
        }
    ])
    repo = init_git_repo(tmp_path / "jseg_repo", config_data=cfg, files={"core/a.py": "a = 1\n"})

    p1, _ = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p1.returncode == 0

    seg_dir = repo / ".lci" / "journal" / "segments"
    seg_dir.mkdir(parents=True, exist_ok=True)
    jsegs = list(seg_dir.glob("*.jseg"))
    if jsegs:
        raw = jsegs[0].read_bytes()
        jsegs[0].write_bytes(raw[: max(1, len(raw) // 2)])
    # Also inject a truncated/corrupted segment file simulating mid-crash write
    (seg_dir / "9999999999999_1_99.jseg").write_bytes(b"TRUNCATED_HEADER_ONLY")

    ph, jh = run_lci(lci_bin, ["history", "--json"], cwd=repo)
    assert ph.returncode == 0
    assert jh is not None

    p2, j2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0
    assert j2 is not None and j2["gate_status"] == "passed"


def test_corrupted_vrc_fail_closed_and_repair(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    marker = tmp_path / "vrc_exec_count.txt"
    marker_s = str(marker).replace("\\", "/")
    cmd = (
        f'"{py}" -c "'
        f"import pathlib; p=pathlib.Path('{marker_s}'); "
        f"n=int(p.read_text())+1 if p.exists() else 1; p.write_text(str(n))\""
    )
    cfg = _base_cfg([
        {
            "id": "core:unit",
            "module": "core",
            "category": "unit",
            "command": cmd,
            "workdir": ".",
            "deps": [],
            "mandatory": True,
            "tier": 1,
            "cache_policy": "hermetic_deterministic",
            "supported_os": ["windows", "linux", "macos"],
            "est_ms": 20,
            "est_ram_mb": 32,
        }
    ])
    repo = init_git_repo(tmp_path / "vrc_repo", config_data=cfg, files={"core/a.py": "a = 1\n"})
    (repo / "core/a.py").write_text("a = 2\n", encoding="utf-8")

    # Run 1: cold execute (count=1)
    p1, j1 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p1.returncode == 0
    assert j1 is not None and j1["plan_and_results"]["selected_tasks"][0]["status"] == "passed"
    assert marker.read_text() == "1"

    # Run 2: cached hit (count stays 1)
    p2, j2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0
    assert j2 is not None and j2["plan_and_results"]["selected_tasks"][0]["status"] == "cached"
    assert marker.read_text() == "1"

    # Corrupt .vrc file
    vrc_files = list((repo / ".lci" / "cache").rglob("*.vrc"))
    assert len(vrc_files) >= 1
    for vf in vrc_files:
        data = bytearray(vf.read_bytes())
        assert len(data) >= 8
        data[len(data) // 2] ^= 0xFF
        data[-1] ^= 0xFF
        vf.write_bytes(bytes(data))

    # cache verify (without --repair) detects corruption
    pv, jv = run_lci(lci_bin, ["cache", "verify", "--json"], cwd=repo)
    assert pv.returncode != 0
    assert jv is not None and jv["cache"]["verify_ok"] is False

    # Fail-closed re-execution on adaptive run (must NOT trust corrupted cache!)
    p3, j3 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p3.returncode == 0
    assert j3 is not None and j3["plan_and_results"]["selected_tasks"][0]["status"] == "passed"
    assert marker.read_text() == "2"

    # Corrupt again and verify `cache verify --repair`
    for vf in (repo / ".lci" / "cache").rglob("*.vrc"):
        data = bytearray(vf.read_bytes())
        data[0] ^= 0xFF
        vf.write_bytes(bytes(data))

    pvr, jvr = run_lci(lci_bin, ["cache", "verify", "--repair", "--json"], cwd=repo)
    assert pvr.returncode == 0
    assert jvr is not None and jvr["cache"]["corrupted_purged"] >= 1

    pv_after, _ = run_lci(lci_bin, ["cache", "verify", "--json"], cwd=repo)
    assert pv_after.returncode == 0


def test_untrusted_repo_and_low_disk_breaker_halt_safely(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    canary = tmp_path / "blocked_canary.txt"
    canary_s = str(canary).replace("\\", "/")
    task = {
        "id": "core:unit",
        "module": "core",
        "category": "unit",
        "command": f'"{py}" -c "open(\'{canary_s}\', \'w\').write(\'RAN\')"',
        "workdir": ".",
        "deps": [],
        "mandatory": True,
        "tier": 1,
        "cache_policy": "hermetic_deterministic",
        "supported_os": ["windows", "linux", "macos"],
        "est_ms": 20,
        "est_ram_mb": 32,
    }

    # 1. Untrusted repo -> exit 3, canary untouched
    untrusted = init_git_repo(tmp_path / "untrusted", config_data=_base_cfg([task], trusted=False), files={"core/a.py": "1\n"})
    pu, ju = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=untrusted)
    assert pu.returncode == 3
    assert ju is not None and ju["gate_status"] == "blocked"
    assert not canary.exists()

    # 2. Low-disk circuit breaker -> exit 3, canary untouched
    lowdisk = init_git_repo(
        tmp_path / "lowdisk",
        config_data=_base_cfg([task], trusted=True, min_free_disk_mb=99999999),
        files={"core/a.py": "1\n"},
    )
    pl, jl = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=lowdisk)
    assert pl.returncode == 3
    assert jl is not None and jl["gate_status"] == "blocked"
    assert not canary.exists()


def test_timeout_kills_grandchild_tree_and_blocks_downstream(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    grandchild_survivor = tmp_path / "grandchild_survived.txt"
    gc_s = str(grandchild_survivor).replace("\\", "/")
    parent_py = tmp_path / "slow_parent.py"
    parent_py.write_text(
        "import subprocess, sys, time, pathlib\n"
        f"subprocess.Popen([sys.executable, '-c', \"import time, pathlib; time.sleep(0.8); pathlib.Path('{gc_s}').write_text('ALIVE')\"])\n"
        "time.sleep(10.0)\n",
        encoding="utf-8",
    )
    parent_py_s = str(parent_py).replace("\\", "/")
    downstream_ran = tmp_path / "downstream_ran.txt"
    ds_s = str(downstream_ran).replace("\\", "/")

    cfg = _base_cfg([
        {
            "id": "core:slow",
            "module": "core",
            "category": "unit",
            "command": f'"{py}" "{parent_py_s}"',
            "workdir": ".",
            "deps": [],
            "mandatory": True,
            "tier": 1,
            "cache_policy": "non_deterministic_or_external",
            "supported_os": ["windows", "linux", "macos"],
            "est_ms": 5000,
            "est_ram_mb": 32,
        },
        {
            "id": "core:downstream",
            "module": "core",
            "category": "unit",
            "command": f'"{py}" -c "open(\'{ds_s}\', \'w\').write(\'RAN\')"',
            "workdir": ".",
            "deps": ["core:slow"],
            "mandatory": True,
            "tier": 1,
            "cache_policy": "hermetic_deterministic",
            "supported_os": ["windows", "linux", "macos"],
            "est_ms": 20,
            "est_ram_mb": 32,
        },
    ])
    repo = init_git_repo(tmp_path / "timeout_repo", config_data=cfg, files={"core/a.py": "1\n"})

    t0 = time.perf_counter()
    pt, jt = run_lci(lci_bin, ["run", "--full", "--timeout-ms", "150", "--json"], cwd=repo, timeout=15.0)
    dt = time.perf_counter() - t0
    assert pt.returncode == 1
    assert dt < 5.0
    assert jt is not None

    statuses = {t["id"]: t["status"] for t in jt["plan_and_results"]["selected_tasks"]}
    assert statuses["core:slow"] == "timed_out"
    assert statuses["core:downstream"] == "blocked"
    assert not downstream_ran.exists()

    # Wait briefly past grandchild sleep window to verify entire process tree was killed
    time.sleep(1.0)
    assert not grandchild_survivor.exists(), "Grandchild process survived timeout kill!"


def test_mid_run_toctou_source_mutation_returns_unknown_exit_4(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    cfg = _base_cfg([
        {
            "id": "core:slow_unit",
            "module": "core",
            "category": "unit",
            "command": f'"{py}" -c "import time; time.sleep(0.45)"',
            "workdir": ".",
            "deps": [],
            "mandatory": True,
            "tier": 1,
            "cache_policy": "hermetic_deterministic",
            "supported_os": ["windows", "linux", "macos"],
            "est_ms": 450,
            "est_ram_mb": 32,
        }
    ])
    repo = init_git_repo(tmp_path / "toctou_repo", config_data=cfg, files={"core/a.py": "x = 1\n"})
    target = repo / "core" / "a.py"
    target.write_text("x = 2\n", encoding="utf-8")

    def _mutate_mid_run() -> None:
        time.sleep(0.15)
        target.write_text("x = 3 # MID_RUN_EDIT\n", encoding="utf-8")

    th = threading.Thread(target=_mutate_mid_run, daemon=True)
    th.start()
    proc = subprocess.run(
        [str(lci_bin), "run", "--adaptive", "--json"],
        cwd=str(repo),
        env=make_tool_env(),
        capture_output=True,
        text=True,
        timeout=30.0,
    )
    th.join(timeout=2.0)

    assert proc.returncode == 4
    rep = __import__("json").loads(proc.stdout)
    assert rep["exit_code"] == 4
    statuses = {t["id"]: t["status"] for t in rep["plan_and_results"]["selected_tasks"]}
    assert statuses["core:slow_unit"] == "unknown"

    # Verify cache was NOT poisoned: next run must execute fresh ("passed"), not "cached"
    p_next, j_next = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p_next.returncode == 0
    assert j_next is not None and j_next["plan_and_results"]["selected_tasks"][0]["status"] == "passed"


def test_flaky_detection_never_masks_failure_and_disables_cache(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    state_file = tmp_path / "flaky_state.txt"
    sf_s = str(state_file).replace("\\", "/")
    # Fails on odd calls (1, 3, 5), passes on even calls (2, 4) with identical source files!
    flaky_cmd = (
        f'"{py}" -c "'
        f"import pathlib, sys; p=pathlib.Path('{sf_s}'); "
        f"n=int(p.read_text())+1 if p.exists() else 1; p.write_text(str(n)); "
        f"sys.exit(0 if n % 2 == 0 else 1)\""
    )
    cfg = _base_cfg([
        {
            "id": "core:flaky",
            "module": "core",
            "category": "unit",
            "command": flaky_cmd,
            "workdir": ".",
            "deps": [],
            "mandatory": True,
            "tier": 1,
            "cache_policy": "hermetic_deterministic",
            "supported_os": ["windows", "linux", "macos"],
            "est_ms": 20,
            "est_ram_mb": 32,
        }
    ])
    repo = init_git_repo(tmp_path / "flaky_repo", config_data=cfg, files={"core/a.py": "x = 1\n"})
    (repo / "core/a.py").write_text("x = 2\n", encoding="utf-8")

    # Run 1: fails
    p1, j1 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p1.returncode == 1
    assert j1 is not None and j1["plan_and_results"]["selected_tasks"][0]["status"] == "failed"

    # Run 2: passes (flip 1: fail -> pass on same hash)
    p2, j2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0
    assert j2 is not None and j2["plan_and_results"]["selected_tasks"][0]["status"] == "passed"

    # Run 3: fails (flip 2: pass -> fail on same hash; NOT cached, NEVER masked as passed!)
    p3, j3 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p3.returncode == 1
    assert j3 is not None and j3["plan_and_results"]["selected_tasks"][0]["status"] == "failed"

    # Run 4: passes (now clearly flaky_candidate)
    p4, j4 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p4.returncode == 0
    assert j4 is not None and j4["plan_and_results"]["selected_tasks"][0]["status"] == "passed"

    # Run 5: because task is flaky_candidate, cache MUST be bypassed -> re-executes and fails (exit 1)!
    p5, j5 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p5.returncode == 1
    assert j5 is not None and j5["plan_and_results"]["selected_tasks"][0]["status"] == "failed"

    # History reports it under --flaky-only
    ph, jh = run_lci(lci_bin, ["history", "--flaky-only", "--json"], cwd=repo)
    assert ph.returncode == 0
    assert jh is not None
    flaky_ids = [e["task_id"] for e in jh["history"]["entries"]]
    assert "core:flaky" in flaky_ids
