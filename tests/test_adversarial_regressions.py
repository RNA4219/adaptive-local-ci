"""Adversarial edge-case regression suite for boundary selection, schema validation, and report rendering."""
from __future__ import annotations

import json
import pathlib
import subprocess
import sys

from jsonschema import Draft202012Validator

from conftest import REPO_ROOT, git_run, init_git_repo, run_lci


def _load_report_validator() -> Draft202012Validator:
    spec = json.loads((REPO_ROOT / "schemas" / "lci_report.schema.json").read_text(encoding="utf-8"))
    Draft202012Validator.check_schema(spec)
    return Draft202012Validator(spec)


def test_outside_module_test_change_caught_by_adaptive(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    test_ok = "import unittest\nclass C(unittest.TestCase):\n    def test_v(self): self.assertEqual(1, 1)\n"
    test_bad = test_ok.replace("1, 1", "1, 2")
    cfg = {
        "schema_version": 1,
        "project_name": "outside-tests",
        "trusted": True,
        "modules": [
            {"id": "lib", "path": "lib", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "app", "path": "app", "language": "python", "deps": [], "dep_confidence": "known"},
        ],
        "tasks": [
            {
                "id": "suite",
                "module": "app",
                "category": "unit",
                "command": f'"{py}" -m unittest discover -s tests',
                "mandatory": True,
                "deps": [],
                "est_ms": 900,
                "cache_policy": "non_deterministic_or_external",
            },
            {
                "id": "lib",
                "module": "lib",
                "category": "unit",
                "command": f'"{py}" -c "print(1)"',
                "mandatory": True,
                "deps": [],
                "est_ms": 900,
                "cache_policy": "non_deterministic_or_external",
            },
        ],
    }
    repo = init_git_repo(
        tmp_path / "outside",
        config_data=cfg,
        files={
            "lib/a.py": "x = 0\n",
            "app/b.py": "x = 0\n",
            "tests/test_unit.py": test_ok,
            ".gitignore": ".lci/\n__pycache__/\n",
        },
    )
    p0, j0 = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo)
    assert p0.returncode == 0 and j0 is not None and j0["gate_status"] == "passed"

    (repo / "tests" / "test_unit.py").write_text(test_bad, encoding="utf-8")
    pa, ja = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert pa.returncode == 1, f"Expected adaptive to fail on outside test edit, got {ja}"
    assert ja is not None and ja["gate_status"] == "failed"
    sel_ids = {t["id"] for t in ja["plan_and_results"]["selected_tasks"]}
    assert "suite" in sel_ids

    pau, jau = run_lci(lci_bin, ["run", "--audit", "--json"], cwd=repo)
    assert pau.returncode == 1 and jau is not None and jau["audit_discrepancies"] == 0


def test_cold_empty_history_zero_diff_runs_mandatory_tasks(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    cfg = {
        "schema_version": 1,
        "project_name": "cold-repo",
        "trusted": True,
        "modules": [{"id": "app", "path": "app", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "check",
                "module": "app",
                "category": "unit",
                "command": f'"{py}" -c "raise SystemExit(1)"',
                "mandatory": True,
                "deps": [],
                "est_ms": 900,
                "cache_policy": "non_deterministic_or_external",
            }
        ],
    }
    repo = init_git_repo(tmp_path / "cold", config_data=cfg, files={"app/b.py": "x = 0\n"})
    p, j = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p.returncode == 1, f"Cold zero-history mandatory failing task must fail, got {j}"
    assert j is not None and j["gate_status"] == "failed"
    assert [t["id"] for t in j["plan_and_results"]["selected_tasks"]] == ["check"]


def test_missing_dep_unknown_module_bad_schema_version_rejected(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    validator = _load_report_validator()
    cases = [
        ("missing_dep", 1, [{"id": "package", "module": "app", "category": "unit", "command": f'"{py}" -c "print(1)"', "deps": ["build"]}]),
        ("unknown_module", 1, [{"id": "check", "module": "ghost", "category": "unit", "command": f'"{py}" -c "print(1)"', "deps": []}]),
        ("bad_version", 99, [{"id": "check", "module": "app", "category": "unit", "command": f'"{py}" -c "print(1)"', "deps": []}]),
    ]
    for name, sver, tasks in cases:
        cfg = {
            "schema_version": sver,
            "project_name": name,
            "trusted": True,
            "modules": [{"id": "app", "path": "app", "language": "python", "deps": [], "dep_confidence": "known"}],
            "tasks": tasks,
        }
        repo = init_git_repo(tmp_path / name, config_data=cfg, files={"app/b.py": "x = 0\n"})
        p, j = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo)
        assert p.returncode == 5, f"{name} should exit 5, got {p.returncode}: {p.stdout} {p.stderr}"
        assert j is not None
        assert list(validator.iter_errors(j)) == [], f"{name} schema errors: {list(validator.iter_errors(j))}"


def test_unsupported_upstream_dep_blocks_downstream_task(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    validator = _load_report_validator()
    cfg = {
        "schema_version": 1,
        "project_name": "unsupported-dep",
        "trusted": True,
        "modules": [
            {"id": "lib", "path": "lib", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "app", "path": "app", "language": "python", "deps": [], "dep_confidence": "known"},
        ],
        "tasks": [
            {
                "id": "build",
                "module": "lib",
                "category": "build",
                "command": f'"{py}" -c "print(1)"',
                "supported_os": ["other-os"],
                "deps": [],
                "mandatory": True,
            },
            {
                "id": "package",
                "module": "app",
                "category": "package",
                "command": f'"{py}" -c "print(2)"',
                "deps": ["build"],
                "mandatory": True,
            },
        ],
    }
    repo = init_git_repo(tmp_path / "unsup", config_data=cfg, files={"lib/a.py": "x=0\n", "app/b.py": "x=0\n"})
    p, j = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo)
    assert p.returncode == 3, f"Downstream of unsupported task must block (exit 3), got {p.returncode}: {j}"
    assert j is not None and j["gate_status"] == "blocked"
    assert list(validator.iter_errors(j)) == []
    sel = {t["id"]: t for t in j["plan_and_results"]["selected_tasks"]}
    assert sel["package"]["status"] == "blocked"
    assert sel["package"]["failure_reason"] == "upstream_dependency_unsupported"


def test_cli_unknown_subcommand_json_and_report_schema_validation(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    validator = _load_report_validator()
    cfg = {
        "schema_version": 1,
        "project_name": "schema-check",
        "trusted": True,
        "modules": [{"id": "app", "path": "app", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [{"id": "check", "module": "app", "category": "unit", "command": "python -c \"print(1)\"", "deps": []}],
    }
    repo = init_git_repo(tmp_path / "schema_repo", config_data=cfg, files={"app/b.py": "x=0\n"})
    for args in (
        ["inspect", "--json"],
        ["doctor", "--json"],
        ["plan", "--adaptive", "--json"],
        ["run", "--full", "--json"],
        ["explain", "--json"],
        ["graph", "--format", "json", "--json"],
        ["history", "--json"],
        ["cache", "stats", "--json"],
        ["no-such-command", "--json"],
    ):
        p, j = run_lci(lci_bin, args, cwd=repo)
        assert j is not None, f"{args} emitted no JSON: stdout={p.stdout!r} stderr={p.stderr!r}"
        errs = [f"{e.json_path}: {e.message}" for e in validator.iter_errors(j)]
        assert errs == [], f"{args} violated lci_report.schema.json: {errs}"
        assert j["exit_code"] == p.returncode


def test_auto_detect_makefile_without_test_target_and_duplicate_id_prevention(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    repo = init_git_repo(
        tmp_path / "autodetect_multi",
        config_data=None,
        files={
            "Makefile": "all:\n\t@echo ok\n",
            "pytest.ini": "[pytest]\n",
            "test_sample.py": "def test_ok(): assert True\n",
        },
    )
    p, j = run_lci(lci_bin, ["init", "--json"], cwd=repo)
    assert p.returncode == 0 and j is not None
    cfg = json.loads((repo / "lci.json").read_text(encoding="utf-8"))
    ids = [t["id"] for t in cfg["tasks"]]
    cmds = [t["command"] for t in cfg["tasks"]]
    assert len(ids) == len(set(ids)), f"Duplicate task IDs generated: {ids}"
    assert "make test" not in cmds, f"Makefile without test: target must not emit 'make test': {cmds}"


def test_windows_deep_path_shared_worktree_cache(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    # Target main_repo ~165-175 chars so git succeeds while .git/lci-shared/cache/vrc/xx/<64-hex>.vrc.PID.SEQ.tmp exceeds 270 chars (> Win32 MAX_PATH 260)
    pad = max(16, 165 - len(str(tmp_path)))
    deep_base = tmp_path / ("d" * min(pad, 64)) / ("w" * max(8, pad - 64))
    deep_base.mkdir(parents=True, exist_ok=True)
    cfg = {
        "schema_version": 1,
        "project_name": "deep-cache",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "core:unit",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "print(\'ok\')"',
                "deps": [],
                "cache_policy": "hermetic_deterministic",
            }
        ],
    }
    main_repo = init_git_repo(deep_base / "main_repo", config_data=cfg, files={"core/a.py": "V = 1\n"})
    wt1 = deep_base / "wt1"
    wt2 = deep_base / "wt2"
    git_run(main_repo, "worktree", "add", "-b", "br1", str(wt1))
    git_run(main_repo, "worktree", "add", "-b", "br2", str(wt2))

    (wt1 / "core" / "a.py").write_text("V = 2\n", encoding="utf-8")
    p1, j1 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=wt1)
    assert p1.returncode == 0 and j1 is not None
    assert j1["plan_and_results"]["selected_tasks"][0]["status"] == "passed"

    (wt2 / "core" / "a.py").write_text("V = 2\n", encoding="utf-8")
    p2, j2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=wt2)
    assert p2.returncode == 0 and j2 is not None
    assert j2["plan_and_results"]["selected_tasks"][0]["status"] == "cached", f"Deep-path shared cache miss: {j2}"


def test_render_benchmark_report_rejects_budget_exceeded_and_missing_inputs(tmp_path: pathlib.Path) -> None:
    sys.path.insert(0, str(REPO_ROOT / "benchmarks"))
    import render_benchmark_report as rbr  # noqa: E402

    bad_sample = {
        "generated_at": "2026-12-18T00:00:00Z",
        "platform": "win32",
        "binary_size_kb": 99999.0,
        "cli_startup_p50_ms": 9999.0,
        "selector_10k_peak_ram_mb": 9999.0,
        "runner_10k_peak_ram_mb": 9999.0,
        "no_change_plan_medium_p50_ms": 12.0,
        "plan_10k_dirty_p50_ms": 120.0,
    }
    in_p = tmp_path / "bad_bench.json"
    out_md = tmp_path / "out.md"
    in_p.write_text(json.dumps(bad_sample), encoding="utf-8")
    rbr.render_report(in_p, out_md)
    txt = out_md.read_text(encoding="utf-8")
    assert "| Distribution Binary Size | `<= 10.0 MB` (`10,240 KB`) | **`99999.0 KB`** (`97.655 MB`) | **FAIL** |" in txt
    assert "| CLI Startup Time (P50) | `<= 20.0 ms` | **`9999.0 ms`** | **FAIL** |" in txt
    assert "| Selector Peak RAM (10,000-File Repo) | `<= 50.0 MB` | **`9999.0 MB`** | **FAIL** |" in txt
    assert "| Runner Supervisor Peak RAM (`--jobs 4`) | `<= 10.0 MB` | **`9999.0 MB`** | **FAIL** |" in txt
    # Missing small no-change or clean 10k measurement MUST yield **MISSING**, never silent PASS!
    assert "| No-Change Plan Generation (`small` / `medium`) | `<= 50.0 ms` | **`MISSING` / `12.0 ms`** | **MISSING** |" in txt
    assert "| 10,000-File Plan Generation (Clean / 1-File Dirty) | `<= 500.0 ms` | **`MISSING` / `120.0 ms`** | **MISSING** |" in txt
