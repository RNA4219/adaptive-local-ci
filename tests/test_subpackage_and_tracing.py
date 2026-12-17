"""Tests for sub-package test narrowing (--sub-package), dynamic dep tracing (--trace-deps), and Unicode/space paths."""
from __future__ import annotations

import pathlib
import sys

from conftest import init_git_repo, run_lci


def test_subpackage_pytest_narrowing_soundness_and_cache_isolation(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    cfg = {
        "schema_version": 1,
        "project_name": "subpkg-py",
        "trusted": True,
        "modules": [
            {"id": "pkg", "path": "pkg", "language": "python", "deps": [], "dep_confidence": "known"}
        ],
        "tasks": [
            {
                "id": "pkg:unit",
                "module": "pkg",
                "category": "unit",
                "command": f'"{py}" -m pytest -q -p no:cacheprovider',
                "workdir": "pkg",
                "deps": [],
                "mandatory": True,
                "est_ms": 900,
                "cache_policy": "hermetic_deterministic",
            }
        ],
    }
    repo = init_git_repo(
        tmp_path / "subpkg",
        config_data=cfg,
        files={
            "pkg/lib.py": "def add(a, b): return a + b\n",
            "pkg/tests/conftest.py": "# shared fixtures\n",
            "pkg/tests/test_alpha.py": "def test_alpha(): assert 1 + 1 == 2\n",
            "pkg/tests/test_broken_untouched.py": "def test_fail(): assert 1 == 2\n",
            ".gitignore": ".lci/\n__pycache__/\n",
        },
    )

    # 1. Edit ONLY test_alpha.py -> --sub-package narrows pytest to tests/test_alpha.py and passes!
    (repo / "pkg" / "tests" / "test_alpha.py").write_text("def test_alpha(): assert 2 + 2 == 4\n", encoding="utf-8")
    p_sub, j_sub = run_lci(lci_bin, ["run", "--adaptive", "--sub-package", "--json"], cwd=repo)
    assert p_sub.returncode == 0 and j_sub is not None, f"Sub-package run failed: {p_sub.stdout} {p_sub.stderr}"
    t0 = j_sub["plan_and_results"]["selected_tasks"][0]
    assert t0["status"] == "passed"
    assert t0["sub_package_filter"] == "tests/test_alpha.py"
    assert '"tests/test_alpha.py"' in t0["effective_command"]

    # 2. CRITICAL SOUNDNESS: partial sub-package pass MUST NOT poison full-module cache!
    # Running without --sub-package MUST execute full module and catch test_broken_untouched.py!
    p_full_mod, j_full_mod = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p_full_mod.returncode == 1 and j_full_mod is not None, (
        f"Full-module adaptive run must NOT hit cache from partial --sub-package pass: {j_full_mod}"
    )
    assert j_full_mod["plan_and_results"]["selected_tasks"][0]["status"] == "failed"

    # 3. Editing shared conftest.py MUST disable sub-package narrowing conservatively
    (repo / "pkg" / "tests" / "conftest.py").write_text("# changed fixture\n", encoding="utf-8")
    p_cf, j_cf = run_lci(lci_bin, ["plan", "--adaptive", "--sub-package", "--json"], cwd=repo)
    assert p_cf.returncode == 0 and j_cf is not None
    assert "sub_package_filter" not in j_cf["plan_and_results"]["selected_tasks"][0]


def test_subpackage_go_and_cargo_plan_filters(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    cfg = {
        "schema_version": 1,
        "project_name": "subpkg-poly",
        "trusted": True,
        "modules": [
            {"id": "gomod", "path": "gomod", "language": "go", "deps": [], "dep_confidence": "known"},
            {"id": "rscrate", "path": "crates/demo", "language": "rust", "deps": [], "dep_confidence": "known"},
        ],
        "tasks": [
            {"id": "gomod:unit", "module": "gomod", "category": "unit", "command": "go test ./...", "workdir": "gomod", "deps": [], "est_ms": 900},
            {"id": "rscrate:unit", "module": "rscrate", "category": "unit", "command": "cargo test -p demo", "workdir": ".", "deps": [], "est_ms": 900},
        ],
    }
    repo = init_git_repo(
        tmp_path / "subpkg_poly",
        config_data=cfg,
        files={
            "gomod/math_test.go": "package gomod\nfunc TestAdd(t *testing.T) {}\nfunc TestSub(t *testing.T) {}\n",
            "crates/demo/tests/integ_smoke.rs": "#[test]\nfn smoke_ok() {}\n",
        },
    )
    (repo / "gomod" / "math_test.go").write_text(
        "package gomod\nfunc TestAdd(t *testing.T) {}\nfunc TestSub(t *testing.T) {}\n// edited\n",
        encoding="utf-8",
    )
    (repo / "crates" / "demo" / "tests" / "integ_smoke.rs").write_text(
        "#[test]\nfn smoke_ok() { assert_eq!(1, 1); }\n",
        encoding="utf-8",
    )
    p, j = run_lci(lci_bin, ["plan", "--adaptive", "--sub-package", "--json"], cwd=repo)
    assert p.returncode == 0 and j is not None
    sel = {t["id"]: t for t in j["plan_and_results"]["selected_tasks"]}
    assert sel["gomod:unit"]["sub_package_filter"] == "TestAdd|TestSub"
    assert '-run "^(TestAdd|TestSub)$"' in sel["gomod:unit"]["effective_command"]
    assert sel["rscrate:unit"]["sub_package_filter"] == "integ_smoke"
    assert "--test integ_smoke" in sel["rscrate:unit"]["effective_command"]


def test_trace_deps_discovers_hidden_cross_module_file_dependency(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    # consumer has ZERO declared or statically-importable dependency on hidden_data!
    # It opens ../hidden_data/magic.txt dynamically at runtime.
    cfg = {
        "schema_version": 1,
        "project_name": "trace-deps-demo",
        "trusted": True,
        "modules": [
            {"id": "hidden_data", "path": "hidden_data", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "consumer", "path": "consumer", "language": "python", "deps": [], "dep_confidence": "known"},
        ],
        "tasks": [
            {
                "id": "hidden_data:unit",
                "module": "hidden_data",
                "category": "unit",
                "command": f'"{py}" -c "print(\'data ok\')"',
                "workdir": "hidden_data",
                "deps": [],
                "est_ms": 900,
                "cache_policy": "hermetic_deterministic",
            },
            {
                "id": "consumer:unit",
                "module": "consumer",
                "category": "unit",
                "command": f'"{py}" check_magic.py',
                "workdir": "consumer",
                "deps": [],
                "est_ms": 900,
                "cache_policy": "hermetic_deterministic",
            },
        ],
    }
    repo = init_git_repo(
        tmp_path / "trace_repo",
        config_data=cfg,
        files={
            "hidden_data/magic.txt": "EXPECTED=42\n",
            "consumer/check_magic.py": (
                "import pathlib\n"
                "p = pathlib.Path('../hidden_data/magic.txt')\n"
                "assert 'EXPECTED=42' in p.read_text(encoding='utf-8')\n"
            ),
            ".gitignore": ".lci/\n__pycache__/\n",
        },
    )

    # Run 1 with --full --trace-deps: dynamically observes consumer -> hidden_data!
    p1, j1 = run_lci(lci_bin, ["run", "--full", "--trace-deps", "--json"], cwd=repo)
    assert p1.returncode == 0 and j1 is not None, f"Trace run failed: {p1.stdout} {p1.stderr}"
    sel1 = {t["id"]: t for t in j1["plan_and_results"]["selected_tasks"]}
    assert sel1["consumer:unit"].get("observed_file_count", 0) >= 1
    obs_tsv = repo / ".lci" / "index" / "observed_deps.tsv"
    assert obs_tsv.exists()
    assert "consumer\thidden_data" in obs_tsv.read_text(encoding="utf-8")

    # Run 2: break hidden_data/magic.txt -> consumer MUST now be selected automatically & FAIL!
    (repo / "hidden_data" / "magic.txt").write_text("EXPECTED=999\n", encoding="utf-8")
    p2, j2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 1 and j2 is not None, f"Dynamically observed dependent must be selected and fail: {j2}"
    sel2 = {t["id"]: t for t in j2["plan_and_results"]["selected_tasks"]}
    assert "consumer:unit" in sel2
    assert sel2["consumer:unit"]["status"] == "failed"


def test_unicode_japanese_and_spaces_in_repo_and_module_paths(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable
    base = tmp_path / "テスト 空間" / "日本語 リポ"
    cfg = {
        "schema_version": 1,
        "project_name": "日本語プロジェクト",
        "trusted": False,
        "modules": [
            {"id": "mod_jp", "path": "モジュール 一", "language": "python", "deps": [], "dep_confidence": "known"}
        ],
        "tasks": [
            {
                "id": "mod_jp:unit",
                "module": "mod_jp",
                "category": "unit",
                "command": f'"{py}" -c "import pathlib; assert pathlib.Path(\'データ.txt\').read_text(encoding=\'utf-8\').strip() == \'合格\'"',
                "workdir": "モジュール 一",
                "deps": [],
                "est_ms": 600,
                "cache_policy": "hermetic_deterministic",
            }
        ],
    }
    repo = init_git_repo(
        base,
        config_data=cfg,
        files={
            "モジュール 一/データ.txt": "合格\n",
            ".gitignore": ".lci/\n",
        },
    )

    # Untrusted repo blocks without --trust
    pb, jb = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert pb.returncode == 3 and jb is not None and jb["gate_status"] == "blocked"

    # Explicit one-shot --trust runs cleanly even inside Japanese + spaces path with --trace-deps
    pr, jr = run_lci(lci_bin, ["run", "--adaptive", "--trust", "--trace-deps", "--json"], cwd=repo)
    assert pr.returncode == 0 and jr is not None, f"Unicode/spaces path run failed: {pr.stdout} {pr.stderr}"
    assert jr["plan_and_results"]["selected_tasks"][0]["status"] == "passed"
