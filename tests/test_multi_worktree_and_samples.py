from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import os
import pathlib
import shutil
import sys

import pytest

from conftest import REPO_ROOT, git_run, init_git_repo, run_lci


def _copy_sample_as_git_repo(sample_name: str, dst: pathlib.Path) -> pathlib.Path:
    src = REPO_ROOT / "examples" / sample_name
    shutil.copytree(src, dst)
    git_run(dst, "init", "-b", "main")
    git_run(dst, "config", "user.name", "LCI Sample Test")
    git_run(dst, "config", "user.email", "lci-sample@example.com")
    git_run(dst, "config", "core.autocrlf", "false")
    git_run(dst, "add", "-A")
    git_run(dst, "commit", "-m", f"seed {sample_name}")
    return dst


def test_four_concurrent_worktrees_shared_cache_and_merge_base_drift(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    cfg = {
        "schema_version": 1,
        "project_name": "multi-wt",
        "trusted": True,
        "budgets": {
            "max_parallel_jobs": 2,
            "max_ram_mb": 2048,
            "min_free_disk_mb": 64,
            "max_cache_mb": 32,
            "max_journal_mb": 16,
            "default_timeout_ms": 15000,
        },
        "global_invalidate_paths": ["lci.json"],
        "modules": [
            {"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known", "lockfiles": [], "build_files": []},
            {"id": "svc", "path": "svc", "language": "python", "deps": ["core"], "dep_confidence": "known", "lockfiles": [], "build_files": []},
        ],
        "tasks": [
            {
                "id": "core:unit",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "print(\'core\')"',
                "workdir": ".",
                "deps": [],
                "mandatory": True,
                "tier": 1,
                "cache_policy": "hermetic_deterministic",
                "supported_os": ["windows", "linux", "macos"],
                "est_ms": 20,
                "est_ram_mb": 32,
            },
            {
                "id": "svc:unit",
                "module": "svc",
                "category": "unit",
                "command": f'"{py}" -c "print(\'svc\')"',
                "workdir": ".",
                "deps": ["core:unit"],
                "mandatory": True,
                "tier": 1,
                "cache_policy": "hermetic_deterministic",
                "supported_os": ["windows", "linux", "macos"],
                "est_ms": 20,
                "est_ram_mb": 32,
            },
        ],
    }

    main_repo = init_git_repo(
        tmp_path / "main_repo",
        config_data=cfg,
        files={"core/a.py": "A = 1\n", "svc/b.py": "B = 1\n"},
    )

    wt_dirs: list[pathlib.Path] = []
    for idx in range(1, 5):
        wt_path = tmp_path / f"wt_{idx}"
        git_run(main_repo, "worktree", "add", "-b", f"agent-{idx}", str(wt_path), "main")
        wt_dirs.append(wt_path)

    # Give worktree 1 & 2 identical edits to svc/b.py, and worktree 3 & 4 clean state
    (wt_dirs[0] / "svc/b.py").write_text("B = 2\n", encoding="utf-8")
    (wt_dirs[1] / "svc/b.py").write_text("B = 2\n", encoding="utf-8")

    # Run all 4 AI agent worktrees concurrently!
    with ThreadPoolExecutor(max_workers=4) as pool:
        results = list(pool.map(lambda d: run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=d), wt_dirs))

    for idx, (proc, rep) in enumerate(results, start=1):
        assert proc.returncode == 0, f"wt_{idx} failed: {proc.stderr}\n{proc.stdout}"
        assert rep is not None and rep["gate_status"] == "passed"

    shared_dir = main_repo / ".git" / "lci-shared"
    assert shared_dir.exists(), "Expected <git_common_dir>/lci-shared directory"

    # Cross-worktree cache sharing: wt_2 re-running identical state gets cached hit
    p_wt2, j_wt2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=wt_dirs[1])
    assert p_wt2.returncode == 0
    assert j_wt2 is not None
    assert any(t["status"] == "cached" for t in j_wt2["plan_and_results"]["selected_tasks"])

    # Advance main branch so worktree 1 experiences merge-base drift!
    (main_repo / "core/a.py").write_text("A = 2\n", encoding="utf-8")
    git_run(main_repo, "add", "-A")
    git_run(main_repo, "commit", "-m", "main advanced")

    p_drift, j_drift = run_lci(lci_bin, ["inspect", "--base", "main", "--json"], cwd=wt_dirs[0])
    assert p_drift.returncode == 0
    assert j_drift is not None
    assert j_drift["change_summary"]["merge_base_drift"] is True
    assert "reverify_against_updated_main" in j_drift["plan_and_results"]["unverified_surfaces"]

    p_req_fresh, _ = run_lci(lci_bin, ["run", "--adaptive", "--base", "main", "--require-fresh-base", "--json"], cwd=wt_dirs[0])
    assert p_req_fresh.returncode == 4


def test_sample_c_mini_math_e2e(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    if not shutil.which("make", path=os.environ.get("PATH", "") + os.pathsep + str(pathlib.Path(os.environ.get("ProgramFiles", "")) / "w64devkit" / "bin")):
        pytest.skip("make/gcc not available")
    repo = _copy_sample_as_git_repo("c_mini_math", tmp_path / "c_mini_math")

    p1, j1 = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo, timeout=180.0)
    assert p1.returncode == 0, p1.stderr
    assert j1 is not None and j1["gate_status"] == "passed"
    assert len(j1["plan_and_results"]["selected_tasks"]) == 4

    # Warm adaptive run should cache all 4
    p2, j2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0
    assert j2 is not None
    assert all(t["status"] == "cached" for t in j2["plan_and_results"]["selected_tasks"])


def test_sample_go_workspace_e2e(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    if not shutil.which("go"):
        pytest.skip("go toolchain not installed")
    repo = _copy_sample_as_git_repo("go_workspace", tmp_path / "go_workspace")

    p1, j1 = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo, timeout=180.0)
    assert p1.returncode == 0, p1.stderr
    assert j1 is not None and j1["gate_status"] == "passed"

    # Modify only app (leaf) -> hashutil & dag should be omitted!
    app_file = repo / "cmd" / "app" / "main.go"
    app_file.write_text(app_file.read_text(encoding="utf-8") + "\n// leaf edit\n", encoding="utf-8")
    p2, j2 = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0
    assert j2 is not None
    sel = {t["id"] for t in j2["plan_and_results"]["selected_tasks"]}
    assert "app:unit" in sel


def test_sample_polyglot_monorepo_e2e(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    if not shutil.which("node"):
        pytest.skip("node runtime not installed")
    if not shutil.which("make", path=os.environ.get("PATH", "") + os.pathsep + str(pathlib.Path(os.environ.get("ProgramFiles", "")) / "w64devkit" / "bin")):
        pytest.skip("make/gcc not available")
    repo = _copy_sample_as_git_repo("polyglot_monorepo", tmp_path / "polyglot_monorepo")

    p1, j1 = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo, timeout=180.0)
    assert p1.returncode == 0, p1.stderr
    assert j1 is not None and j1["gate_status"] == "passed"
    assert len(j1["plan_and_results"]["selected_tasks"]) == 6

    # Edit py_analytics -> py_analytics:unit and contract_gate:verify must be selected, js_sdk:unit omitted
    py_mod = repo / "py_analytics" / "analytics" / "metrics.py"
    py_mod.write_text(py_mod.read_text(encoding="utf-8") + "\n# minor edit\n", encoding="utf-8")
    p2, j2 = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0
    assert j2 is not None
    sel = {t["id"] for t in j2["plan_and_results"]["selected_tasks"]}
    assert "py_analytics:unit" in sel
    assert "contract_gate:verify" in sel
    assert "js_sdk:unit" not in sel


def test_benchmark_lifecycle_1000_runs_bounded_storage(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    cfg = {
        "schema_version": 1,
        "project_name": "bench-lifecycle",
        "trusted": True,
        "budgets": {
            "max_parallel_jobs": 2,
            "max_ram_mb": 2048,
            "min_free_disk_mb": 64,
            "max_cache_mb": 8,
            "max_journal_mb": 4,
            "default_timeout_ms": 10000,
        },
        "global_invalidate_paths": ["lci.json"],
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known", "lockfiles": [], "build_files": []}],
        "tasks": [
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
                "est_ms": 10,
                "est_ram_mb": 16,
            }
        ],
    }
    repo = init_git_repo(tmp_path / "bench_repo", config_data=cfg, files={"core/a.py": "x = 1\n"})

    pb, jb = run_lci(lci_bin, ["benchmark", "--iterations", "10", "--lifecycle-runs", "1000", "--json"], cwd=repo, timeout=90.0)
    assert pb.returncode == 0, pb.stderr
    assert jb is not None
    bm = jb["benchmark"]
    assert bm["lifecycle_runs"] == 1000
    ckpts = {c["runs"]: c for c in bm["lifecycle_checkpoints"]}
    for expected_r in (10, 100, 1000):
        assert expected_r in ckpts, f"Missing checkpoint {expected_r}"
        assert ckpts[expected_r]["total_bytes"] <= 96 * 1024 * 1024
        assert ckpts[expected_r]["cache_bytes"] <= 16 * 1024 * 1024
        assert ckpts[expected_r]["journal_bytes"] <= 16 * 1024 * 1024

    # Verify temp lifecycle dir was cleaned up
    assert not (repo / ".lci" / "tmp" / "bench_lifecycle").exists()
