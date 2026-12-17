from __future__ import annotations

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

from conftest import REPO_ROOT, git_run, make_tool_env, run_lci


def _sample_two_mod_config(*, trusted: bool = True, failing: bool = False) -> dict:
    py = sys.executable.replace("\\", "/")
    core_cmd = f'"{py}" -c "import sys; sys.exit({1 if failing else 0})"'
    api_cmd = f'"{py}" -c "print(\'api ok\')"'
    tier2_cmd = f'"{py}" -c "print(\'e2e ok\')"'
    return {
        "schema_version": 1,
        "project_name": "cli-unit-sample",
        "trusted": trusted,
        "budgets": {
            "max_parallel_jobs": 2,
            "max_ram_mb": 2048,
            "min_free_disk_mb": 64,
            "max_cache_mb": 16,
            "max_journal_mb": 8,
            "default_timeout_ms": 15000,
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
            },
            {
                "id": "api",
                "path": "api",
                "language": "python",
                "deps": ["core"],
                "dep_confidence": "known",
                "lockfiles": [],
                "build_files": [],
            },
        ],
        "tasks": [
            {
                "id": "core:unit",
                "module": "core",
                "category": "unit",
                "command": core_cmd,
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
                "id": "api:unit",
                "module": "api",
                "category": "unit",
                "command": api_cmd,
                "workdir": ".",
                "deps": ["core:unit"],
                "mandatory": True,
                "tier": 1,
                "cache_policy": "hermetic_deterministic",
                "supported_os": ["windows", "linux", "macos"],
                "est_ms": 20,
                "est_ram_mb": 32,
            },
            {
                "id": "api:integration",
                "module": "api",
                "category": "integration",
                "command": tier2_cmd,
                "workdir": ".",
                "deps": ["api:unit"],
                "mandatory": True,
                "tier": 2,
                "cache_policy": "hermetic_deterministic",
                "supported_os": ["windows", "linux", "macos"],
                "est_ms": 40,
                "est_ram_mb": 48,
            },
        ],
    }


def _assert_report_envelope(rep: dict) -> None:
    assert rep["schema"] == "lci.report.v1"
    for key in (
        "command",
        "mode",
        "exit_code",
        "gate_status",
        "optimality_class",
        "selection_strategy",
        "timings_ms",
        "change_summary",
        "history_freshness",
        "plan_and_results",
        "non_guarantees",
    ):
        assert key in rep, f"Missing envelope field: {key}"

    tm = rep["timings_ms"]
    for tkey in (
        "change_detect_ms",
        "impact_and_select_ms",
        "dag_plan_ms",
        "execution_wall_ms",
        "journal_commit_ms",
        "total_wall_ms",
        "first_failure_ms",
    ):
        assert tkey in tm, f"Missing timings_ms.{tkey}"

    cs = rep["change_summary"]
    assert "impact_scope" in cs
    assert "known_modules" in cs["impact_scope"]
    assert "estimated_modules" in cs["impact_scope"]
    assert "unknown_escalation" in cs["impact_scope"]

    pr = rep["plan_and_results"]
    assert "selected_tasks" in pr
    assert "omitted_tasks" in pr
    assert "unverified_surfaces" in pr
    assert "rerun_targets" in pr
    assert len(rep["non_guarantees"]) >= 1

    for om in pr["omitted_tasks"]:
        for field in (
            "task_id",
            "omission_reason",
            "related_changes",
            "dependencies_evaluated",
            "history_referenced",
            "policy_applied",
            "decision_assumptions",
            "non_guaranteed_scope",
        ):
            assert field in om, f"Omitted task missing 8-field audit item '{field}': {om}"


def test_c_source_safety_and_binary_budget(lci_bin: pathlib.Path) -> None:
    src_dir = REPO_ROOT / "src"
    inc_dir = REPO_ROOT / "include"
    c_files = list(src_dir.glob("*.c")) + list(inc_dir.glob("*.h"))
    assert len(c_files) >= 2

    unsafe_pat = re.compile(r"\b(strcpy|strcat|sprintf|gets)\s*\(")
    for cf in c_files:
        text = cf.read_text(encoding="utf-8", errors="replace")
        matches = unsafe_pat.findall(text)
        assert not matches, f"Unsafe C string function(s) {matches} found in {cf}"

    bin_size = lci_bin.stat().st_size
    assert 0 < bin_size <= 10 * 1024 * 1024, f"Binary size {bin_size} exceeds 10 MB cap"

    # Verify zero non-system runtime DLL dependencies on Windows (or ldd on POSIX)
    if os.name == "nt":
        objdump = shutil.which("objdump") or str(pathlib.Path(os.environ.get("ProgramFiles", "")) / "w64devkit" / "bin" / "objdump.exe")
        if pathlib.Path(objdump).exists():
            res = subprocess.run([objdump, "-p", str(lci_bin)], capture_output=True, text=True, check=True)
            dlls = re.findall(r"DLL Name:\s*(\S+)", res.stdout)
            allowed_prefixes = ("kernel32.dll", "msvcrt.dll", "advapi32.dll", "psapi.dll", "user32.dll", "shell32.dll", "ucrtbase.dll", "api-ms-win-")
            non_system = [d for d in dlls if not d.lower().startswith(allowed_prefixes)]
            assert non_system == [], f"Unexpected non-system DLLs: {non_system}"


def test_version_and_help(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    p_ver, j_ver = run_lci(lci_bin, ["--version", "--json"], cwd=tmp_path)
    assert p_ver.returncode == 0
    assert j_ver is not None and j_ver["version"] == "1.1.0"

    p_help, _ = run_lci(lci_bin, ["--help"], cwd=tmp_path)
    assert p_help.returncode == 0
    assert "adaptive-local-ci" in p_help.stdout


def test_all_cli_commands_and_json_contract(lci_bin: pathlib.Path, temp_git_repo, tmp_path: pathlib.Path) -> None:
    # 1. lci init on an auto-detected C repo
    init_repo = temp_git_repo(
        "init_repo",
        config_data=None,
        files={
            "Makefile": "all:\n\t@echo ok\n",
            "main.c": "int main(void) { return 0; }\n",
        },
    )
    p_init, j_init = run_lci(lci_bin, ["init", "--trust", "--json"], cwd=init_repo)
    assert p_init.returncode == 0, p_init.stderr
    assert j_init is not None
    _assert_report_envelope(j_init)
    assert (init_repo / "lci.json").exists()
    assert json.loads((init_repo / "lci.json").read_text(encoding="utf-8"))["trusted"] is True

    # init without --force fails with exit 5 if lci.json exists
    p_init_dup, _ = run_lci(lci_bin, ["init", "--json"], cwd=init_repo)
    assert p_init_dup.returncode == 5

    # init with --force succeeds
    p_init_force, _ = run_lci(lci_bin, ["init", "--trust", "--force", "--json"], cwd=init_repo)
    assert p_init_force.returncode == 0

    # 2. Sample repo for inspect, doctor, plan, run modes, explain, graph, history, cache, benchmark
    repo = temp_git_repo(
        "sample_repo",
        config_data=_sample_two_mod_config(trusted=True),
        files={
            "core/a.py": "def add(x, y): return x + y\n",
            "api/b.py": "def ok(): return True\n",
        },
    )
    # Modify core/a.py so delta is non-empty
    (repo / "core/a.py").write_text("def add(x, y): return x + y + 0\n", encoding="utf-8")

    # inspect
    p_insp, j_insp = run_lci(lci_bin, ["inspect", "--json"], cwd=repo)
    assert p_insp.returncode == 0
    _assert_report_envelope(j_insp)
    assert j_insp["command"] == "inspect"

    # doctor --fast & --strict
    p_doc_fast, j_doc_fast = run_lci(lci_bin, ["doctor", "--fast", "--json"], cwd=repo)
    assert p_doc_fast.returncode == 0
    assert j_doc_fast is not None and j_doc_fast["doctor"]["resident_daemons"] == 0
    assert j_doc_fast["doctor"]["binary_within_budget"] is True

    p_doc_strict, j_doc_strict = run_lci(lci_bin, ["doctor", "--strict", "--json"], cwd=repo)
    assert p_doc_strict.returncode == 0
    assert j_doc_strict is not None and j_doc_strict["doctor"]["cache_integrity_ok"] is True

    # plan (--adaptive, --fast, --full, --audit)
    for mflag in ("--adaptive", "--fast", "--full", "--audit"):
        p_plan, j_plan = run_lci(lci_bin, ["plan", mflag, "--json"], cwd=repo)
        assert p_plan.returncode == 0, f"plan {mflag} failed: {p_plan.stderr}"
        _assert_report_envelope(j_plan)
        assert j_plan["mode"] == "plan_only"

    # run --fast (with --require-integration-ready => exit 2 & fast_partial_only because api:integration is tier 2!)
    p_fast_req, j_fast_req = run_lci(lci_bin, ["run", "--fast", "--require-integration-ready", "--json"], cwd=repo)
    assert p_fast_req.returncode == 2
    assert j_fast_req is not None and j_fast_req["gate_status"] == "fast_partial_only"
    _assert_report_envelope(j_fast_req)

    # run --fast without --require-integration-ready => exit 0 with gate_status == fast_partial_only
    p_fast_ok, j_fast_ok = run_lci(lci_bin, ["run", "--fast", "--json"], cwd=repo)
    assert p_fast_ok.returncode == 0
    assert j_fast_ok is not None and j_fast_ok["gate_status"] == "fast_partial_only"

    # run --adaptive
    p_run, j_run = run_lci(lci_bin, ["run", "--adaptive", "--jobs", "2", "--json"], cwd=repo)
    assert p_run.returncode == 0
    assert j_run is not None and j_run["gate_status"] == "passed"
    _assert_report_envelope(j_run)

    # run --full
    p_full, j_full = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo)
    assert p_full.returncode == 0
    assert j_full is not None and j_full["mode"] == "full"

    # run --audit (clean agreement => audit_discrepancies == 0, exit 0)
    p_aud, j_aud = run_lci(lci_bin, ["run", "--audit", "--json"], cwd=repo)
    assert p_aud.returncode == 0
    assert j_aud is not None and j_aud["audit_discrepancies"] == 0

    # explain (all & single task)
    p_exp, j_exp = run_lci(lci_bin, ["explain", "--json"], cwd=repo)
    assert p_exp.returncode == 0
    assert j_exp is not None and len(j_exp["explanations"]) == 3

    p_exp1, j_exp1 = run_lci(lci_bin, ["explain", "api:unit", "--json"], cwd=repo)
    assert p_exp1.returncode == 0
    assert j_exp1 is not None and len(j_exp1["explanations"]) == 1

    # graph json & dot
    p_gj, j_gj = run_lci(lci_bin, ["graph", "--format", "json", "--json"], cwd=repo)
    assert p_gj.returncode == 0
    assert j_gj is not None and j_gj["graph"]["has_cycle"] is False
    assert len(j_gj["graph"]["topo_order"]) == 3

    p_gd, _ = run_lci(lci_bin, ["graph", "--format", "dot"], cwd=repo)
    assert p_gd.returncode == 0
    assert "digraph lci_graph" in p_gd.stdout

    # history
    p_hist, j_hist = run_lci(lci_bin, ["history", "--limit", "5", "--json"], cwd=repo)
    assert p_hist.returncode == 0
    assert j_hist is not None and j_hist["history"]["total_entries"] >= 1

    # cache stats / verify / gc
    p_cs, j_cs = run_lci(lci_bin, ["cache", "stats", "--json"], cwd=repo)
    assert p_cs.returncode == 0
    assert j_cs is not None and "cat5_cache_bytes" in j_cs["cache"]

    p_cv, j_cv = run_lci(lci_bin, ["cache", "verify", "--json"], cwd=repo)
    assert p_cv.returncode == 0
    assert j_cv is not None and j_cv["cache"]["verify_ok"] is True

    p_gc, j_gc = run_lci(lci_bin, ["cache", "gc", "--max-cache-mb", "8", "--max-journal-mb", "4", "--json"], cwd=repo)
    assert p_gc.returncode == 0
    assert j_gc is not None and j_gc["cache"]["subcommand"] == "gc"

    # benchmark
    p_bm, j_bm = run_lci(lci_bin, ["benchmark", "--iterations", "5", "--json"], cwd=repo)
    assert p_bm.returncode == 0
    assert j_bm is not None and j_bm["benchmark"]["iterations"] == 5

    # global flags --repo and --shared-state
    ext_shared = tmp_path / "ext_shared_state"
    p_glob, _ = run_lci(lci_bin, ["--repo", str(repo), "--shared-state", str(ext_shared), "cache", "stats", "--json"], cwd=tmp_path)
    assert p_glob.returncode == 0


def test_exit_codes_0_to_5(lci_bin: pathlib.Path, temp_git_repo) -> None:
    # Exit 1: failing task + first_failure_ms populated
    fail_repo = temp_git_repo(
        "fail_repo",
        config_data=_sample_two_mod_config(trusted=True, failing=True),
        files={"core/a.py": "x = 1\n", "api/b.py": "y = 2\n"},
    )
    p1, j1 = run_lci(lci_bin, ["run", "--full", "--json"], cwd=fail_repo)
    assert p1.returncode == 1
    assert j1 is not None and j1["exit_code"] == 1
    assert j1["timings_ms"]["first_failure_ms"] is not None
    assert "core:unit" in j1["plan_and_results"]["rerun_targets"]

    # Exit 2: audit discrepancy when Adaptive omits an unrelated failing task!
    py = sys.executable.replace("\\", "/")
    audit_cfg = _sample_two_mod_config(trusted=True, failing=False)
    # Make api:integration fail even though only core/a.py is unrelated? Actually make a disjoint module fail!
    audit_cfg["modules"].append({"id": "web", "path": "web", "language": "python", "deps": [], "dep_confidence": "known", "lockfiles": [], "build_files": []})
    audit_cfg["tasks"].append({
        "id": "web:unit",
        "module": "web",
        "category": "unit",
        "command": f'"{py}" -c "import sys; sys.exit(1)"',
        "workdir": ".",
        "deps": [],
        "mandatory": True,
        "tier": 1,
        "cache_policy": "hermetic_deterministic",
        "supported_os": ["windows", "linux", "macos"],
        "est_ms": 20,
        "est_ram_mb": 32,
    })
    audit_repo = temp_git_repo(
        "audit_repo",
        config_data=audit_cfg,
        files={"core/a.py": "x = 1\n", "api/b.py": "y = 2\n", "web/c.py": "z = 3\n"},
    )
    # Establish clean journal/baseline on core first, then dirty core/a.py
    git_run(audit_repo, "add", "-A")
    (audit_repo / "core/a.py").write_text("x = 2\n", encoding="utf-8")
    p2, j2 = run_lci(lci_bin, ["run", "--audit", "--json"], cwd=audit_repo)
    assert p2.returncode == 2
    assert j2 is not None and j2["audit_discrepancies"] >= 1

    # Exit 3: untrusted repo
    untrusted_repo = temp_git_repo(
        "untrusted_repo",
        config_data=_sample_two_mod_config(trusted=False),
        files={"core/a.py": "x = 1\n", "api/b.py": "y = 2\n"},
    )
    p3, j3 = run_lci(lci_bin, ["run", "--json"], cwd=untrusted_repo)
    assert p3.returncode == 3
    assert j3 is not None and j3["gate_status"] == "blocked"

    # Exit 5: invalid CLI args & malformed lci.json
    p5_cli, _ = run_lci(lci_bin, ["unknown_subcommand", "--json"], cwd=fail_repo)
    assert p5_cli.returncode == 5

    p5_flag, _ = run_lci(lci_bin, ["run", "--nonexistent-flag", "--json"], cwd=fail_repo)
    assert p5_flag.returncode == 5

    bad_repo = temp_git_repo("bad_json_repo", config_data=None, files={"lci.json": "{ bad json !!!"})
    p5_cfg, _ = run_lci(lci_bin, ["plan", "--json"], cwd=bad_repo)
    assert p5_cfg.returncode == 5
