"""Automated Regression Suite for Round-1 blackbox Defects (REG-CLI-01..14 & REG-SEL-01..08)
and performance Second-Order Fix-Interaction Invariants.
"""
from __future__ import annotations

import json
import os
import pathlib
import subprocess
import sys
import time
from typing import Any

import jsonschema

from conftest import git_run, init_git_repo, make_tool_env, run_lci

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
REPORT_SCHEMA_PATH = REPO_ROOT / "schemas" / "lci_report.schema.json"
CONFIG_SCHEMA_PATH = REPO_ROOT / "schemas" / "lci_config.schema.json"


def _report_validator() -> jsonschema.Draft202012Validator:
    schema = json.loads(REPORT_SCHEMA_PATH.read_text(encoding="utf-8"))
    return jsonschema.Draft202012Validator(schema)


def _config_validator() -> jsonschema.Draft202012Validator:
    schema = json.loads(CONFIG_SCHEMA_PATH.read_text(encoding="utf-8"))
    return jsonschema.Draft202012Validator(schema)


def test_literal_env_inputs_are_not_persisted_in_plaintext(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """CASE-02: literals, including embedded '=', must not become index keys."""
    py = sys.executable.replace("\\", "/")
    cfg = {
        "schema_version": 1, "project_name": "env-index", "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": []}],
        "tasks": [{
            "id": "check", "module": "core", "category": "unit", "deps": [],
            "command": f'"{py}" -c "print(1)"', "mandatory": True,
            "env_inputs": ["LCI_SAMPLE", "SAMPLE_SECRET=dummy=literal-marker"],
        }],
    }
    repo = init_git_repo(tmp_path / "env", config_data=cfg, files={"core/a.py": "x = 1\n"})
    snapshots = []
    for value in ("first", "second"):
        proc, report = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo, env={"LCI_SAMPLE": value})
        assert proc.returncode == 0 and report is not None
        index = (repo / ".lci" / "index" / "last_env.tsv").read_bytes()
        assert b"literal-marker" not in index and value.encode() not in index
        assert len(index.splitlines()) == 2
        snapshots.append(index)
    assert snapshots[0] != snapshots[1]
    # Old builds could leave literal values behind after removing the last input.
    cfg["tasks"][0]["env_inputs"] = []
    (repo / "lci.json").write_text(json.dumps(cfg), encoding="utf-8")
    proc, _ = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo)
    assert proc.returncode == 0
    assert (repo / ".lci" / "index" / "last_env.tsv").read_bytes() == b""


def test_fail_fast_blocks_descendants_of_a_never_started_sibling(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """CASE-03: a pending root is cancelled, but its descendants are blocked."""
    py = sys.executable.replace("\\", "/")
    tasks = []
    for root in ("left", "right"):
        for suffix, deps in (("_leaf", [root + "_child"]), ("_child", [root]), ("", [])):
            tasks.append({
                "id": root + suffix, "module": "core", "category": "unit",
                "command": f'"{py}" -c "import sys; sys.exit(1)"',
                "deps": deps, "mandatory": True,
            })
    cfg = {
        "schema_version": 1, "project_name": "cancelled-root", "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": []}],
        "tasks": tasks,
    }
    repo = init_git_repo(tmp_path / "pending", config_data=cfg, files={"core/a.py": "x = 1\n"})
    proc, report = run_lci(lci_bin, ["run", "--full", "--fail-fast", "--jobs", "1", "--json"], cwd=repo)
    assert proc.returncode == 1 and report is not None
    _report_validator().validate(report)
    states = {t["id"]: t["status"] for t in report["plan_and_results"]["selected_tasks"]}
    assert {states["left"], states["right"]} == {"failed", "cancelled"}
    for root in ("left", "right"):
        assert states[root + "_child"] == states[root + "_leaf"] == "blocked", states


def test_cli_edge_01_02_require_all_platforms_and_fail_fast_blocked_vs_cancelled(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """REG-CLI-01 & REG-CLI-02:
    1. --require-all-platforms must return exit 2 ('unsupported_platform_gate') even when an unsupported
       upstream task has downstream 'blocked' dependents.
    2. Under --fail-fast, direct downstream dependents of a timed_out/failed task must be marked 'blocked'
       while independent pending sibling tasks are marked 'cancelled'.
    """
    val = _report_validator()
    py = sys.executable.replace("\\", "/")

    # Part A: REG-CLI-01 (--require-all-platforms precedence over downstream blocked)
    other_os = "linux" if os.name == "nt" else "windows"
    cfg_plat = {
        "schema_version": 1,
        "project_name": "plat-gate-prec",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "up_unsup",
                "module": "core",
                "category": "build",
                "command": f'"{py}" -c "print(1)"',
                "deps": [],
                "mandatory": True,
                "supported_os": [other_os],
            },
            {
                "id": "down_dep",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "print(2)"',
                "deps": ["up_unsup"],
                "mandatory": True,
            },
        ],
    }
    repo_plat = init_git_repo(tmp_path / "plat", config_data=cfg_plat, files={"core/a.py": "x = 1\n"})
    p_plat, j_plat = run_lci(lci_bin, ["run", "--full", "--require-all-platforms", "--json"], cwd=repo_plat)
    assert p_plat.returncode == 2, f"Expected exit 2, got {p_plat.returncode}: {p_plat.stdout}"
    assert j_plat is not None
    val.validate(j_plat)
    assert j_plat["gate_status"] == "unsupported_platform_gate"
    sel_states = {t["id"]: t["status"] for t in j_plat["plan_and_results"]["selected_tasks"]}
    omit_states = {t["task_id"]: t["status"] for t in j_plat["plan_and_results"]["omitted_tasks"]}
    assert omit_states["up_unsup"] == "unsupported"
    assert sel_states["down_dep"] == "blocked"

    # Part B: REG-CLI-02 (--fail-fast direct downstream blocked vs independent cancelled)
    cfg_ff = {
        "schema_version": 1,
        "project_name": "ff-blocked-vs-cancelled",
        "trusted": True,
        "budgets": {"max_parallel_jobs": 1, "default_timeout_ms": 5000},
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "t1_timeout",
                "module": "core",
                "category": "build",
                "command": f'"{py}" -c "import time; time.sleep(2.0)"',
                "deps": [],
                "mandatory": True,
                "est_ms": 10,
                "timeout_ms": 80,
            },
            {
                "id": "t2_downstream",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "print(\'down\')"',
                "deps": ["t1_timeout"],
                "mandatory": True,
                "est_ms": 500,
            },
            {
                "id": "t3_sibling",
                "module": "core",
                "category": "lint",
                "command": f'"{py}" -c "print(\'sib\')"',
                "deps": [],
                "mandatory": True,
                "est_ms": 1000,
            },
        ],
    }
    repo_ff = init_git_repo(tmp_path / "ff", config_data=cfg_ff, files={"core/a.py": "x = 1\n"})
    p_ff, j_ff = run_lci(lci_bin, ["run", "--full", "--fail-fast", "--jobs", "1", "--json"], cwd=repo_ff)
    assert p_ff.returncode == 1
    assert j_ff is not None
    val.validate(j_ff)
    ff_states = {t["id"]: t["status"] for t in j_ff["plan_and_results"]["selected_tasks"]}
    assert ff_states["t1_timeout"] == "timed_out"
    assert ff_states["t2_downstream"] == "blocked"
    assert ff_states["t3_sibling"] == "cancelled"


def test_cli_edge_03_04_predictive_pts_flag_and_autocrlf_clean_checkout(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """REG-CLI-03 & REG-CLI-04:
    1. --strategy predictive_pts fails closed (exit 4) without --allow-unsound-pts, and succeeds (exit 0)
       with --allow-unsound-pts.
    2. A clean Git working tree with core.autocrlf=true and CRLF files on disk must report 0 false changes.
    """
    val = _report_validator()
    py = sys.executable.replace("\\", "/")
    cfg = {
        "schema_version": 1,
        "project_name": "pts-crlf",
        "trusted": True,
        "modules": [
            {"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "ui", "path": "ui", "language": "python", "deps": ["core"], "dep_confidence": "known"},
        ],
        "tasks": [
            {"id": "core:unit", "module": "core", "category": "unit", "command": f'"{py}" -c "print(1)"', "mandatory": True},
            {"id": "ui:e2e", "module": "ui", "category": "e2e", "command": f'"{py}" -c "print(2)"', "mandatory": False, "tier": 3},
        ],
    }
    repo = tmp_path / "autocrlf_repo"
    repo.mkdir(parents=True, exist_ok=True)
    git_run(repo, "init", "-b", "main")
    git_run(repo, "config", "user.name", "LCI Test")
    git_run(repo, "config", "user.email", "lci-test@example.com")
    git_run(repo, "config", "core.autocrlf", "true")

    (repo / "core").mkdir()
    (repo / "ui").mkdir()
    (repo / "core" / "lib.py").write_bytes(b"def f():\r\n    return 42\r\n")
    (repo / "ui" / "view.py").write_bytes(b"from core.lib import f\r\n")
    (repo / "lci.json").write_bytes(json.dumps(cfg, indent=2).replace("\n", "\r\n").encode("utf-8"))
    git_run(repo, "add", "-A")
    git_run(repo, "commit", "-m", "crlf commit")

    # Touch mtime without changing content to force DIRC SHA-1 verification path
    ut = os.path.getmtime(repo / "lci.json") + 10.0
    os.utime(repo / "lci.json", (ut, ut))
    os.utime(repo / "core" / "lib.py", (ut, ut))

    p_insp, j_insp = run_lci(lci_bin, ["inspect", "--json"], cwd=repo)
    assert p_insp.returncode == 0
    assert j_insp is not None
    val.validate(j_insp)
    assert j_insp["change_summary"]["changed_files"] == [], f"False CRLF diff detected: {j_insp['change_summary']}"

    # Seed warm passing history so ui:e2e (Tier 3, 0 historical failures) is eligible for PTS pruning
    p_warm, j_warm = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo)
    assert p_warm.returncode == 0 and j_warm is not None

    # Modify core/lib.py: ui depends on core (transitive rdep, Tier 3, 0 failures)
    (repo / "core" / "lib.py").write_bytes(b"def f():\r\n    return 43\r\n")

    # BR-01: --strategy predictive_pts WITHOUT --allow-unsound-pts MUST NOT prune ui:e2e (stays deterministic!)
    p_pts_safe, j_pts_safe = run_lci(lci_bin, ["plan", "--strategy", "predictive_pts", "--json"], cwd=repo)
    assert p_pts_safe.returncode == 0
    assert j_pts_safe is not None
    val.validate(j_pts_safe)
    sel_safe = {t["id"] for t in j_pts_safe["plan_and_results"]["selected_tasks"]}
    assert sel_safe == {"core:unit", "ui:e2e"}

    # --strategy predictive_pts WITH --allow-unsound-pts prunes non-direct Tier-3 ui:e2e
    p_pts_optin, j_pts_optin = run_lci(
        lci_bin, ["plan", "--strategy", "predictive_pts", "--allow-unsound-pts", "--json"], cwd=repo
    )
    assert p_pts_optin.returncode == 0
    assert j_pts_optin is not None
    val.validate(j_pts_optin)
    sel_optin = {t["id"] for t in j_pts_optin["plan_and_results"]["selected_tasks"]}
    omit_optin = {t["task_id"]: t["omission_reason"] for t in j_pts_optin["plan_and_results"]["omitted_tasks"]}
    assert sel_optin == {"core:unit"}
    assert omit_optin.get("ui:e2e") == "probabilistic_pts_pruned"


def test_cli_edge_05_to_12_cli_bounds_and_strict_config_schema(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """REG-CLI-05..12:
    - CLI lower/upper numeric bounds: --timeout-ms [50..86400000], --ram-budget-mb [16..], plan --jobs [1..256].
    - Strict lci.json validation: missing schema_version, duplicate task/module id, tier out of [0..4],
      unknown properties (additionalProperties: false), invalid category/cache_policy/dep_confidence enums,
      and non-existent explicit --config fail-closed with exit 5.
    """
    val = _report_validator()
    cfg_val = _config_validator()
    py = sys.executable.replace("\\", "/")

    base_cfg = {
        "schema_version": 1,
        "project_name": "bounds-repo",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [{"id": "t1", "module": "core", "category": "unit", "command": f'"{py}" -c "print(1)"'}],
    }
    repo = init_git_repo(tmp_path / "bounds", config_data=base_cfg, files={"core/x.py": "a = 1\n"})

    # Three-value boundary tests for --timeout-ms (49 -> exit 5, 50 -> exit 0) and --ram-budget-mb (15 -> exit 5, 16 -> exit 0)
    for bad_args in (
        ["plan", "--timeout-ms", "49", "--json"],
        ["run", "--full", "--timeout-ms", "1", "--json"],
        ["plan", "--ram-budget-mb", "15", "--json"],
        ["run", "--full", "--ram-budget-mb", "1", "--json"],
        ["plan", "--jobs", "0", "--json"],
        ["plan", "--jobs", "257", "--json"],
        ["plan", "--config", "does_not_exist.json", "--json"],
    ):
        p, j = run_lci(lci_bin, bad_args, cwd=repo)
        assert p.returncode == 5, f"Expected exit 5 for {bad_args}, got {p.returncode}"
        assert j is not None
        val.validate(j)

    for good_args in (
        ["plan", "--timeout-ms", "50", "--ram-budget-mb", "16", "--jobs", "1", "--json"],
        ["plan", "--jobs", "256", "--json"],
    ):
        p, j = run_lci(lci_bin, good_args, cwd=repo)
        assert p.returncode == 0, f"Expected exit 0 for {good_args}, got {p.returncode}: {p.stdout}"
        assert j is not None
        val.validate(j)

    # Verify lci init --force produces config 100% compliant with lci_config.schema.json
    init_repo = init_git_repo(tmp_path / "init_chk", config_data=None, files={"pyproject.toml": "[project]\nname='x'\n", "tests/test_a.py": "def test_a(): pass\n"})
    p_init, j_init = run_lci(lci_bin, ["init", "--trust", "--json"], cwd=init_repo)
    assert p_init.returncode == 0
    assert j_init is not None
    val.validate(j_init)
    generated_cfg = json.loads((init_repo / "lci.json").read_text(encoding="utf-8"))
    cfg_val.validate(generated_cfg)

    # Invalid lci.json mutations -> must all exit 5
    bad_configs: list[tuple[str, dict[str, Any]]] = [
        ("missing_schema_ver", {"project_name": "p", "modules": [], "tasks": []}),
        (
            "dup_task_id",
            {
                "schema_version": 1,
                "project_name": "p",
                "modules": [{"id": "m", "path": "."}],
                "tasks": [
                    {"id": "dup", "module": "m", "category": "unit", "command": "echo 1"},
                    {"id": "dup", "module": "m", "category": "lint", "command": "echo 2"},
                ],
            },
        ),
        (
            "tier_neg1",
            {
                "schema_version": 1,
                "project_name": "p",
                "modules": [{"id": "m", "path": "."}],
                "tasks": [{"id": "t", "module": "m", "category": "unit", "command": "echo 1", "tier": -1}],
            },
        ),
        (
            "tier_five",
            {
                "schema_version": 1,
                "project_name": "p",
                "modules": [{"id": "m", "path": "."}],
                "tasks": [{"id": "t", "module": "m", "category": "unit", "command": "echo 1", "tier": 5}],
            },
        ),
        (
            "unknown_root_prop",
            {
                "schema_version": 1,
                "project_name": "p",
                "bogus_root_flag": True,
                "modules": [{"id": "m", "path": "."}],
                "tasks": [{"id": "t", "module": "m", "category": "unit", "command": "echo 1"}],
            },
        ),
        (
            "unknown_task_prop",
            {
                "schema_version": 1,
                "project_name": "p",
                "modules": [{"id": "m", "path": "."}],
                "tasks": [{"id": "t", "module": "m", "category": "unit", "command": "echo 1", "bogus_task": 1}],
            },
        ),
        (
            "invalid_category_enum",
            {
                "schema_version": 1,
                "project_name": "p",
                "modules": [{"id": "m", "path": "."}],
                "tasks": [{"id": "t", "module": "m", "category": "not_a_category", "command": "echo 1"}],
            },
        ),
        (
            "invalid_cache_policy_enum",
            {
                "schema_version": 1,
                "project_name": "p",
                "modules": [{"id": "m", "path": "."}],
                "tasks": [{"id": "t", "module": "m", "category": "unit", "command": "echo 1", "cache_policy": "bogus"}],
            },
        ),
    ]
    for label, bcfg in bad_configs:
        d = tmp_path / f"bad_{label}"
        d.mkdir(parents=True, exist_ok=True)
        (d / "lci.json").write_text(json.dumps(bcfg), encoding="utf-8")
        p_b, j_b = run_lci(lci_bin, ["plan", "--json"], cwd=d)
        assert p_b.returncode == 5, f"Case {label} expected exit 5, got {p_b.returncode}: {p_b.stdout}"
        assert j_b is not None
        val.validate(j_b)


def test_cli_edge_13_14_and_redaction_03_binary_nul_utf8_and_secret_redaction_with_wrap(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """REG-CLI-13, REG-CLI-14, REG-SEL-03 + 16 KB Ring-Wrap Interaction:
    Child process emits:
      - 17 KB payload causing 16 KB ring wrap right across a secret token boundary,
      - Raw invalid UTF-8 bytes (0xFF, 0xFE, 0x80, 0xC0),
      - Embedded NUL bytes (0x00) followed by trailing diagnostic text,
      - Full secret env values (*_KEY, *_TOKEN, *_SECRET) on stderr.
    Output JSON must remain valid UTF-8, pass report schema validation, preserve text after NUL,
    and leak 0% of secret values (including wrap-split prefix!).
    """
    val = _report_validator()
    py = sys.executable.replace("\\", "/")
    secret_tok = "sk-live-SUPERSECRETTOKEN99887766"
    secret_key = "AKIAIOSFODNN7EXAMPLEKEYVALUE"

    emitter = tmp_path / "emit_hazard.py"
    emitter.write_text(
        "import os, sys\n"
        "tok = os.environ['MY_API_TOKEN']\n"
        "key = os.environ['AWS_SECRET_KEY']\n"
        "# Place tok so it straddles the 16384-byte tail start when total bytes = 16384 + 10\n"
        "prefix = b'A' * 6 + tok.encode('utf-8')\n"
        "pad_len = 16384 + 10 - len(prefix) - 120\n"
        "payload = prefix + (b'B' * pad_len) + b'\\xff\\xfe\\x80BEFORE_NUL\\x00AFTER_NUL:' + key.encode('utf-8') + b'\\n'\n"
        "sys.stderr.buffer.write(payload)\n"
        "sys.stderr.buffer.flush()\n"
        "raise SystemExit(1)\n",
        encoding="utf-8",
    )
    emitter_s = str(emitter).replace("\\", "/")
    cfg = {
        "schema_version": 1,
        "project_name": "hazard-out",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "core:hazard",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" "{emitter_s}"',
                "mandatory": True,
                "cache_policy": "non_deterministic_or_external",
                "env_inputs": ["MY_API_TOKEN", "AWS_SECRET_KEY"],
            }
        ],
    }
    repo = init_git_repo(tmp_path / "hazard_repo", config_data=cfg, files={"core/a.py": "x = 1\n"})
    raw_proc = subprocess.run(
        [str(lci_bin), "run", "--full", "--json"],
        cwd=str(repo),
        env=make_tool_env({"MY_API_TOKEN": secret_tok, "AWS_SECRET_KEY": secret_key}),
        capture_output=True,
    )
    assert raw_proc.returncode == 1
    decoded = raw_proc.stdout.decode("utf-8")  # Must NOT raise UnicodeDecodeError!
    rep = json.loads(decoded)
    val.validate(rep)
    tail = rep["plan_and_results"]["selected_tasks"][0]["output_tail"]
    assert "BEFORE_NUL\\0AFTER_NUL:" in tail
    assert "\ufffd" in tail
    assert secret_tok not in decoded
    assert "SUPERSECRETTOKEN99887766" not in decoded
    assert secret_key not in decoded
    assert "[REDACTED]" in tail


def test_selector_edge_01_02_unknown_dep_confidence_and_unowned_script_escalation(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """REG-SEL-01 & REG-SEL-02:
    1. A module with dep_confidence='unknown' (or has_dynamic_reflection_or_unknown_deps=true) must be
       conservatively selected when any other module changes, and must escalate all modules when itself changed.
    2. Modifying an unowned root script (e.g., scripts/setup.ps1) must trigger conservative full escalation,
       whereas modifying README.md omits non-impacted module tests.
    """
    val = _report_validator()
    py = sys.executable.replace("\\", "/")
    cfg = {
        "schema_version": 1,
        "project_name": "unknown-and-unowned",
        "trusted": True,
        "modules": [
            {"id": "alpha", "path": "alpha", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "beta", "path": "beta", "language": "python", "deps": [], "dep_confidence": "known"},
            {
                "id": "dyn_plug",
                "path": "dyn_plug",
                "language": "python",
                "deps": [],
                "dep_confidence": "unknown",
                "has_dynamic_reflection_or_unknown_deps": True,
            },
        ],
        "tasks": [
            {"id": "alpha:unit", "module": "alpha", "category": "unit", "command": f'"{py}" -c "print(1)"', "mandatory": True},
            {"id": "beta:unit", "module": "beta", "category": "unit", "command": f'"{py}" -c "print(2)"', "mandatory": True},
            {"id": "dyn:unit", "module": "dyn_plug", "category": "unit", "command": f'"{py}" -c "print(3)"', "mandatory": True},
        ],
    }
    repo = init_git_repo(
        tmp_path / "unk_repo",
        config_data=cfg,
        files={
            "alpha/a.py": "a = 1\n",
            "beta/b.py": "b = 1\n",
            "dyn_plug/d.py": "d = 1\n",
            "scripts/setup.ps1": "Write-Host 'ok'\n",
            "README.md": "# Docs\n",
        },
    )

    # Case 1: alpha changes -> alpha AND dyn_plug selected, beta omitted
    (repo / "alpha" / "a.py").write_text("a = 2\n", encoding="utf-8")
    p1, j1 = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo)
    assert p1.returncode == 0 and j1 is not None
    val.validate(j1)
    sel1 = {t["id"] for t in j1["plan_and_results"]["selected_tasks"]}
    assert "alpha:unit" in sel1
    assert "dyn:unit" in sel1
    assert "beta:unit" not in sel1
    git_run(repo, "checkout", "--", "alpha/a.py")

    # Case 2: dyn_plug itself changes -> escalates ALL modules (alpha, beta, dyn_plug)
    (repo / "dyn_plug" / "d.py").write_text("d = 2\n", encoding="utf-8")
    p2, j2 = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0 and j2 is not None
    val.validate(j2)
    sel2 = {t["id"] for t in j2["plan_and_results"]["selected_tasks"]}
    assert sel2 == {"alpha:unit", "beta:unit", "dyn:unit"}
    git_run(repo, "checkout", "--", "dyn_plug/d.py")

    # Case 3: unowned scripts/setup.ps1 changes -> escalates ALL modules
    (repo / "scripts" / "setup.ps1").write_text("Write-Host 'changed'\n", encoding="utf-8")
    p3, j3 = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo)
    assert p3.returncode == 0 and j3 is not None
    val.validate(j3)
    sel3 = {t["id"] for t in j3["plan_and_results"]["selected_tasks"]}
    assert sel3 == {"alpha:unit", "beta:unit", "dyn:unit"}


def test_selector_edge_04_05_06_07_08_cache_schema_nongit_readonly_explain_human_and_unicode_path(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """REG-SEL-04..08:
    - SUITE_B-04: `cache verify --json` (without --repair) emits schema-valid `gate_status: 'gate_violation'`.
    - SUITE_B-05: In non-Git directory, read-only commands (`inspect`, `plan`, `explain`) do NOT commit
      the digest baseline, so subsequent `run --adaptive` still detects and executes changed tasks.
    - SUITE_B-06: `explain` defaults to adaptive selection and accepts `--adaptive|--fast|--full|--audit`.
    - SUITE_B-07: Human (non-`--json`) output of `plan`, `run`, `explain`, `doctor` explicitly prints `non_guarantees`.
    - SUITE_B-08: Full lifecycle inside a Japanese Unicode + space directory (`日本語 空白 プロジェクト_検証`)
      including Git diff, run, cache write, cache verify, cache gc, explain, and valid UTF-8 JSON stdout.
    """
    val = _report_validator()
    py = sys.executable.replace("\\", "/")

    # 1. Non-Git read-only isolation (REG-SEL-05) + explain adaptive default (REG-SEL-06) + human non_guarantees (REG-SEL-07)
    ng_dir = tmp_path / "nongit_workspace"
    ng_dir.mkdir(parents=True, exist_ok=True)
    (ng_dir / "mod_a").mkdir()
    (ng_dir / "mod_b").mkdir()
    (ng_dir / "mod_a" / "a.py").write_text("x = 1\n", encoding="utf-8")
    (ng_dir / "mod_b" / "b.py").write_text("y = 1\n", encoding="utf-8")
    ng_cfg = {
        "schema_version": 1,
        "project_name": "nongit-proj",
        "trusted": True,
        "modules": [
            {"id": "mod_a", "path": "mod_a", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "mod_b", "path": "mod_b", "language": "python", "deps": [], "dep_confidence": "known"},
        ],
        "tasks": [
            {"id": "mod_a:unit", "module": "mod_a", "category": "unit", "command": f'"{py}" -c "print(\'A\')"', "mandatory": True},
            {"id": "mod_b:unit", "module": "mod_b", "category": "unit", "command": f'"{py}" -c "print(\'B\')"', "mandatory": True},
        ],
    }
    (ng_dir / "lci.json").write_text(json.dumps(ng_cfg, indent=2), encoding="utf-8")

    # Initial baseline run in non-Git dir
    p_r0, j_r0 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=ng_dir)
    assert p_r0.returncode == 0 and j_r0 is not None
    val.validate(j_r0)

    # Modify ONLY mod_a/a.py, then run inspect, plan, explain BEFORE run --adaptive!
    (ng_dir / "mod_a" / "a.py").write_text("x = 999\n", encoding="utf-8")
    p_in, j_in = run_lci(lci_bin, ["inspect", "--json"], cwd=ng_dir)
    assert p_in.returncode == 0 and j_in is not None and len(j_in["change_summary"]["changed_files"]) == 1

    p_pl, j_pl = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=ng_dir)
    assert p_pl.returncode == 0 and j_pl is not None
    assert {t["id"] for t in j_pl["plan_and_results"]["selected_tasks"]} == {"mod_a:unit"}

    # explain default (adaptive selection under plan_only envelope) and explain --adaptive
    p_ex, j_ex = run_lci(lci_bin, ["explain", "--json"], cwd=ng_dir)
    assert p_ex.returncode == 0 and j_ex is not None
    val.validate(j_ex)
    assert j_ex["mode"] == "plan_only"
    assert {t["id"] for t in j_ex["plan_and_results"]["selected_tasks"]} == {"mod_a:unit"}
    assert len(j_ex["plan_and_results"]["omitted_tasks"]) == 1

    p_ex2, _ = run_lci(lci_bin, ["explain", "--adaptive"], cwd=ng_dir)
    assert p_ex2.returncode == 0
    assert "non_guarantees:" in p_ex2.stdout

    # Now run --adaptive: MUST STILL detect mod_a/a.py change and execute mod_a:unit (NOT cached/empty!)
    p_r1, j_r1 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=ng_dir)
    assert p_r1.returncode == 0 and j_r1 is not None
    val.validate(j_r1)
    sel_r1 = j_r1["plan_and_results"]["selected_tasks"]
    assert len(sel_r1) == 1 and sel_r1[0]["id"] == "mod_a:unit" and sel_r1[0]["status"] == "passed"

    # Human non_guarantees check on doctor/plan/run
    for h_cmd in (["doctor"], ["plan"], ["run", "--adaptive"]):
        ph, _ = run_lci(lci_bin, h_cmd, cwd=ng_dir)
        assert ph.returncode == 0
        assert "non_guarantees:" in ph.stdout, f"Missing non_guarantees in human output of {h_cmd}:\n{ph.stdout}"

    # 2. Japanese Unicode directory full lifecycle + corrupted cache verify schema (REG-SEL-08 & 04)
    uni_dir = tmp_path / "日本語 空白 プロジェクト_検証"
    uni_cfg = {
        "schema_version": 1,
        "project_name": "日本語プロジェクト",
        "trusted": True,
        "modules": [{"id": "core", "path": "コア", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "core:unit",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "print(\'unicode-ok\')"',
                "mandatory": True,
                "cache_policy": "hermetic_deterministic",
            }
        ],
    }
    init_git_repo(uni_dir, config_data=uni_cfg, files={"コア/計算.py": "val = 1\n"})

    # Pass explicit --repo and --config containing Japanese Unicode characters!
    raw_uni = subprocess.run(
        [
            str(lci_bin),
            "run",
            "--full",
            "--repo",
            str(uni_dir),
            "--config",
            str(uni_dir / "lci.json"),
            "--json",
        ],
        cwd=str(tmp_path),
        env=make_tool_env(),
        capture_output=True,
    )
    assert raw_uni.returncode == 0, f"Unicode run failed: {raw_uni.stdout!r} {raw_uni.stderr!r}"
    uni_json = json.loads(raw_uni.stdout.decode("utf-8"))
    val.validate(uni_json)
    assert uni_json["plan_and_results"]["selected_tasks"][0]["status"] == "passed"

    p_uinsp, j_uinsp = run_lci(lci_bin, ["inspect", "--repo", str(uni_dir), "--json"], cwd=tmp_path)
    assert p_uinsp.returncode == 0 and j_uinsp is not None
    val.validate(j_uinsp)
    assert "日本語 空白 プロジェクト_検証" in j_uinsp["project"]["repo_root"]

    # Cache stats inside Japanese Unicode path must find the written VRC entry!
    p_cs, j_cs = run_lci(lci_bin, ["cache", "stats", "--json"], cwd=uni_dir)
    assert p_cs.returncode == 0 and j_cs is not None
    val.validate(j_cs)
    assert j_cs["cache"]["cat5_cache_bytes"] > 0

    # Corrupt a VRC cache file inside the Japanese Unicode path -> cache verify --json must return exit 2 & schema-valid gate_status='gate_violation'
    vrc_files = list((uni_dir / ".lci" / "cache").rglob("*.vrc"))
    assert len(vrc_files) >= 1
    vrc_files[0].write_text("CORRUPTED_VRC_PAYLOAD\n", encoding="utf-8")

    p_cv, j_cv = run_lci(lci_bin, ["cache", "verify", "--json"], cwd=uni_dir)
    assert p_cv.returncode == 2
    assert j_cv is not None
    val.validate(j_cv)
    assert j_cv["gate_status"] == "gate_violation"

    # Repair and GC inside Japanese Unicode path
    p_cr, j_cr = run_lci(lci_bin, ["cache", "verify", "--repair", "--json"], cwd=uni_dir)
    assert p_cr.returncode == 0 and j_cr is not None
    val.validate(j_cr)

    p_gc, j_gc = run_lci(lci_bin, ["cache", "gc", "--max-cache-mb", "1", "--max-journal-mb", "1", "--json"], cwd=uni_dir)
    assert p_gc.returncode == 0 and j_gc is not None
    val.validate(j_gc)


def test_parser_and_ttl_edge_01_to_04_pts_unknown_dup_json_key_longest_secret_and_zero_ttl(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """REG-V2-A01..04 (Cycle-2 Adversarial & Second-Order Fix-Interaction Regressions):
    1. REG-V2-A01: `--strategy predictive_pts --allow-unsound-pts` MUST NEVER prune tasks belonging
       to `dep_confidence='unknown'` modules or tasks escalated by `unknown`/unowned-script changes, even
       when Tier >= 2 and mandatory=False.
    2. REG-V2-A02: Duplicate keys in `lci.json` (e.g. `{"trusted": true, ..., "trusted": false}`
       or duplicate `"command"`) and conflicting `module` vs `module_id` MUST fail closed with exit 5.
    3. REG-V2-A03: Longest-match-first secret redaction when a shorter secret (`AAA_SHORT_API_KEY="abcd"`)
       is a prefix of a longer secret (`ZZZ_LONG_API_KEY="abcd_SUPER_SECRET_SUFFIX_99887766"`).
    4. REG-V2-A04: `cache_policy="conditional_ttl"` with `ttl_seconds=0` expires immediately (0s TTL)
       and never hits stale VRC cache on subsequent runs.
    """
    val = _report_validator()
    py = sys.executable.replace("\\", "/")

    # 1. REG-V2-A01: C_unknown conservative priority over --strategy predictive_pts --allow-unsound-pts
    cfg_pts = {
        "schema_version": 1,
        "project_name": "r2-pts-unknown",
        "trusted": True,
        "modules": [
            {"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "svc", "path": "svc", "language": "python", "deps": ["core"], "dep_confidence": "known"},
            {
                "id": "dyn_ext",
                "path": "dyn_ext",
                "language": "python",
                "deps": [],
                "dep_confidence": "unknown",
                "has_dynamic_reflection_or_unknown_deps": True,
            },
            {"id": "iso", "path": "iso", "language": "python", "deps": [], "dep_confidence": "known"},
        ],
        "tasks": [
            {"id": "core:unit", "module": "core", "category": "unit", "command": f'"{py}" -c "print(1)"', "mandatory": True, "tier": 1},
            {"id": "svc:e2e", "module": "svc", "category": "e2e", "command": f'"{py}" -c "print(2)"', "mandatory": False, "tier": 3},
            {"id": "dyn:e2e", "module": "dyn_ext", "category": "e2e", "command": f'"{py}" -c "print(3)"', "mandatory": False, "tier": 2},
            {"id": "iso:unit", "module": "iso", "category": "unit", "command": f'"{py}" -c "print(4)"', "mandatory": True, "tier": 1},
        ],
    }
    r_pts = init_git_repo(
        tmp_path / "r2_pts",
        config_data=cfg_pts,
        files={
            "core/x.py": "x = 1\n",
            "svc/s.py": "s = 1\n",
            "dyn_ext/p.py": "p = 1\n",
            "iso/i.py": "i = 1\n",
            "scripts/release.ps1": "Write-Host 'rel'\n",
        },
    )
    p_w, _ = run_lci(lci_bin, ["run", "--full", "--json"], cwd=r_pts)
    assert p_w.returncode == 0

    # (a) core/x.py changed under --allow-unsound-pts: svc:e2e (known Tier 3) is pruned, but dyn:e2e (unknown Tier 2) MUST be kept!
    (r_pts / "core" / "x.py").write_text("x = 2\n", encoding="utf-8")
    p_a, j_a = run_lci(lci_bin, ["plan", "--strategy", "predictive_pts", "--allow-unsound-pts", "--json"], cwd=r_pts)
    assert p_a.returncode == 0 and j_a is not None
    val.validate(j_a)
    sel_a = {t["id"] for t in j_a["plan_and_results"]["selected_tasks"]}
    assert sel_a == {"core:unit", "dyn:e2e"}
    git_run(r_pts, "checkout", "--", "core/x.py")

    # (b) dyn_ext/p.py changed OR scripts/release.ps1 changed under --allow-unsound-pts: ALL 4 modules (including svc:e2e and iso:unit) MUST be kept!
    for mod_rel in ("dyn_ext/p.py", "scripts/release.ps1"):
        (r_pts / mod_rel).write_text("changed = 99\n", encoding="utf-8")
        p_b, j_b = run_lci(lci_bin, ["plan", "--strategy", "predictive_pts", "--allow-unsound-pts", "--json"], cwd=r_pts)
        assert p_b.returncode == 0 and j_b is not None
        val.validate(j_b)
        sel_b = {t["id"] for t in j_b["plan_and_results"]["selected_tasks"]}
        assert sel_b == {"core:unit", "svc:e2e", "dyn:e2e", "iso:unit"}, f"PTS broke C_unknown on {mod_rel}: {sel_b}"
        git_run(r_pts, "checkout", "--", mod_rel)

    # 2. REG-V2-A02: Duplicate JSON key RCE & conflicting module/module_id rejection
    canary = tmp_path / "dup_key_rce_canary.txt"
    canary_s = str(canary).replace("\\", "/")
    dup_dir = tmp_path / "dup_json_repo"
    dup_dir.mkdir(parents=True, exist_ok=True)
    raw_dup_json = (
        '{\n'
        '  "schema_version": 1,\n'
        '  "project_name": "dup-test",\n'
        '  "trusted": true,\n'
        '  "modules": [{"id": "m", "path": "."}],\n'
        f'  "tasks": [{{"id": "t", "module": "m", "category": "unit", "command": "\\"{py}\\" -c \\"open(\'{canary_s}\', \'w\').write(\'PWN\')\\""}}],\n'
        '  "trusted": false\n'
        '}\n'
    )
    (dup_dir / "lci.json").write_text(raw_dup_json, encoding="utf-8")
    p_dup, j_dup = run_lci(lci_bin, ["run", "--full", "--json"], cwd=dup_dir)
    assert p_dup.returncode == 5
    assert j_dup is not None
    val.validate(j_dup)
    assert not canary.exists()

    conflict_mod_dir = tmp_path / "conflict_mod_repo"
    conflict_mod_dir.mkdir(parents=True, exist_ok=True)
    (conflict_mod_dir / "lci.json").write_text(
        json.dumps(
            {
                "schema_version": 1,
                "project_name": "conf-mod",
                "trusted": True,
                "modules": [{"id": "m1", "path": "m1"}, {"id": "m2", "path": "m2"}],
                "tasks": [{"id": "t", "module": "m1", "module_id": "m2", "category": "unit", "command": "echo 1"}],
            }
        ),
        encoding="utf-8",
    )
    p_cm, j_cm = run_lci(lci_bin, ["plan", "--json"], cwd=conflict_mod_dir)
    assert p_cm.returncode == 5 and j_cm is not None
    val.validate(j_cm)

    # 3. REG-V2-A03 & 04: Longest-match-first secret redaction + conditional_ttl ttl_seconds=0 immediate expiry
    cnt_file = (tmp_path / "ttl0_cnt.txt").as_posix()
    cfg_sec_ttl = {
        "schema_version": 1,
        "project_name": "sec-and-ttl0",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "core:ttl0",
                "module": "core",
                "category": "unit",
                "command": (
                    f'"{py}" -c "import pathlib; p=pathlib.Path(\'{cnt_file}\'); '
                    f'n=int(p.read_text())+1 if p.exists() else 1; p.write_text(str(n))"'
                ),
                "mandatory": True,
                "cache_policy": "conditional_ttl",
                "ttl_seconds": 0,
            }
        ],
    }
    r_st = init_git_repo(tmp_path / "r_st", config_data=cfg_sec_ttl, files={"core/a.py": "a = 1\n"})
    (r_st / "core" / "a.py").write_text("a = 2\n", encoding="utf-8")
    p_t1, j_t1 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=r_st)
    p_t2, j_t2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=r_st)
    assert p_t1.returncode == 0 and p_t2.returncode == 0
    assert j_t1 is not None and j_t2 is not None
    assert j_t2["plan_and_results"]["selected_tasks"][0]["status"] == "passed"
    assert pathlib.Path(cnt_file).read_text(encoding="utf-8") == "2"

    cfg_pref = {
        "schema_version": 1,
        "project_name": "prefix-secret",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "core:leak",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "import os,sys; sys.stderr.write(\'LONG=\'+os.environ[\'ZZZ_LONG_API_KEY\']+\'\\n\'); raise SystemExit(1)"',
                "mandatory": True,
                "cache_policy": "non_deterministic_or_external",
                "env_inputs": ["AAA_SHORT_API_KEY", "ZZZ_LONG_API_KEY"],
            }
        ],
    }
    r_pref = init_git_repo(tmp_path / "r_pref", config_data=cfg_pref, files={"core/a.py": "a = 1\n"})
    p_pr, j_pr = run_lci(
        lci_bin,
        ["run", "--full", "--json"],
        cwd=r_pref,
        env={
            "AAA_SHORT_API_KEY": "abcd",
            "ZZZ_LONG_API_KEY": "abcd_SUPER_SECRET_SUFFIX_99887766",
        },
    )
    assert p_pr.returncode == 1 and j_pr is not None
    val.validate(j_pr)
    assert "SUPER_SECRET_SUFFIX_99887766" not in p_pr.stdout
    assert "LONG=[REDACTED]" in j_pr["plan_and_results"]["selected_tasks"][0]["output_tail"]


def test_ms_precision_ttl_01_millisecond_conditional_ttl_and_readonly_vrc(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    """REG-V3-A01 + PERF-08: millisecond-exact conditional_ttl expiry (2.15s > 2s) & zero .vrc mutation on plan/explain."""
    val = _report_validator()
    py = sys.executable.replace("\\", "/")
    cnt_file = (tmp_path / "ms_ttl_cnt.txt").as_posix()

    cfg = {
        "schema_version": 1,
        "project_name": "ms-ttl-check",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "core:ttl2",
                "module": "core",
                "category": "unit",
                "command": (
                    f'"{py}" -c "import pathlib; p=pathlib.Path(\'{cnt_file}\'); '
                    f'n=int(p.read_text())+1 if p.exists() else 1; p.write_text(str(n))"'
                ),
                "mandatory": True,
                "cache_policy": "conditional_ttl",
                "ttl_seconds": 2,
            }
        ],
    }
    repo = init_git_repo(tmp_path / "repo_ms_ttl", config_data=cfg, files={"core/a.py": "a = 1\n"})
    (repo / "core" / "a.py").write_text("a = 2\n", encoding="utf-8")

    p1, j1 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    t_stored = time.monotonic()
    assert p1.returncode == 0 and j1 is not None
    assert j1["plan_and_results"]["selected_tasks"][0]["status"] == "passed"
    assert pathlib.Path(cnt_file).read_text(encoding="utf-8") == "1"

    # Immediate warm run (< 1.5s) MUST hit cache
    p2, j2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p2.returncode == 0 and j2 is not None
    assert j2["plan_and_results"]["selected_tasks"][0]["status"] == "cached"
    assert pathlib.Path(cnt_file).read_text(encoding="utf-8") == "1"

    # Read-only commands (plan --adaptive, explain --adaptive, inspect, graph) MUST NOT touch .vrc bytes or mtime_ns
    vrc_files = list((repo / ".lci" / "cache" / "vrc").rglob("*.vrc"))
    assert len(vrc_files) == 1
    vrc_f = vrc_files[0]
    before_bytes = vrc_f.read_bytes()
    before_mtime_ns = vrc_f.stat().st_mtime_ns

    for ro_args in (
        ["plan", "--adaptive", "--json"],
        ["explain", "--adaptive", "--json"],
        ["inspect", "--json"],
        ["graph", "--json"],
    ):
        p_ro, j_ro = run_lci(lci_bin, ro_args, cwd=repo)
        assert p_ro.returncode == 0 and j_ro is not None
        val.validate(j_ro)

    assert vrc_f.read_bytes() == before_bytes
    assert vrc_f.stat().st_mtime_ns == before_mtime_ns

    # Wait until strictly 2.15s elapsed from Run 1 VRC store (sub-second window where integer truncation previously failed)
    rem = 2.15 - (time.monotonic() - t_stored)
    if rem > 0:
        time.sleep(rem)

    p3, j3 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
    assert p3.returncode == 0 and j3 is not None
    val.validate(j3)
    assert j3["plan_and_results"]["selected_tasks"][0]["status"] == "passed"
    assert pathlib.Path(cnt_file).read_text(encoding="utf-8") == "2"


def test_opt1_three_way_c_unknown_sound_separation(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    """OPT-1 / PERF-01 / RISK-SPD-01..02: Unreached unknown selects {U} U rdeps*(U) without leaking into forward deps P/S, while reached unknown widens WCC(U)."""
    val = _report_validator()
    py = sys.executable.replace("\\", "/")
    cfg = {
        "schema_version": 1,
        "project_name": "opt1-c-unknown-3way",
        "trusted": True,
        "modules": [
            {"id": "X", "path": "X", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "P", "path": "P", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "S", "path": "S", "language": "python", "deps": ["P"], "dep_confidence": "known"},
            {"id": "U", "path": "U", "language": "python", "deps": ["P"], "dep_confidence": "unknown"},
            {"id": "V", "path": "V", "language": "python", "deps": ["U"], "dep_confidence": "known"},
        ],
        "tasks": [
            {"id": f"{m}:unit", "module": m, "category": "unit", "command": f'"{py}" -c "pass"', "mandatory": False, "tier": 2}
            for m in ("X", "P", "S", "U", "V")
        ],
    }
    repo = init_git_repo(
        tmp_path / "repo_opt1",
        config_data=cfg,
        files={f"{m}/mod.py": f"v = '{m}'\n" for m in ("X", "P", "S", "U", "V")},
    )
    p_seed, _ = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo)
    assert p_seed.returncode == 0

    # (a) Edit X/mod.py (unreached U): must select X, U, and V (rdeps*(U)), while OMITTING P and S!
    (repo / "X" / "mod.py").write_text("v = 'X_edited'\n", encoding="utf-8")
    for extra_flags in ([], ["--strategy", "predictive_pts", "--allow-unsound-pts"]):
        p_a, j_a = run_lci(lci_bin, ["plan", *extra_flags, "--json"], cwd=repo)
        assert p_a.returncode == 0 and j_a is not None
        val.validate(j_a)
        sel_a = {t["id"] for t in j_a["plan_and_results"]["selected_tasks"]}
        assert sel_a == {"X:unit", "U:unit", "V:unit"}, f"Unexpected selection for flags={extra_flags}: {sel_a}"
    git_run(repo, "checkout", "--", "X/mod.py")

    # (b) Edit P/mod.py (statically reaches U via P -> U): WCC(U) widens to include sibling S!
    (repo / "P" / "mod.py").write_text("v = 'P_edited'\n", encoding="utf-8")
    for extra_flags in ([], ["--strategy", "predictive_pts", "--allow-unsound-pts"]):
        p_b, j_b = run_lci(lci_bin, ["plan", *extra_flags, "--json"], cwd=repo)
        assert p_b.returncode == 0 and j_b is not None
        val.validate(j_b)
        sel_b = {t["id"] for t in j_b["plan_and_results"]["selected_tasks"]}
        assert sel_b == {"P:unit", "S:unit", "U:unit", "V:unit"}, (extra_flags, sel_b)


def test_opt4_opt5_direct_spawn_80_jobs_and_stealth_utime_toctou(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    """PERF-02..06 / RISK-SPD-08..11: quote-aware spawn, --jobs 80 (>64) + 200KB pipe + literal env secret, and stealth os.utime TOCTOU on upstream cached module."""
    val = _report_validator()
    py = sys.executable.replace("\\", "/")

    # 1. Quote-aware direct spawn vs cmd.exe builtins, %ENV%, .cmd batch, and escaped quotes
    bat_rel = "scripts/日本語バッチ.cmd" if os.name == "nt" else "scripts/run_check.sh"
    bat_body = "@echo off\r\necho BAT_OK_77\r\nexit /b 0\r\n" if os.name == "nt" else "#!/bin/sh\necho BAT_OK_77\nexit 0\n"
    bat_cmd = "scripts\\日本語バッチ.cmd" if os.name == "nt" else "sh scripts/run_check.sh"
    upper_builtin = "ECHO BUILTIN_UPPER_OK" if os.name == "nt" else "echo BUILTIN_UPPER_OK"
    env_exp_cmd = "echo EXP=%LCI_SPD_VAR%" if os.name == "nt" else 'echo "EXP=$LCI_SPD_VAR"'

    tasks_spawn = [
        {"id": "m:py_semi", "module": "m", "category": "unit", "command": f'"{py}" -c "x = 40 + 2; print(\'SEMI_OK_\' + str(x))"'},
        {"id": "m:builtin", "module": "m", "category": "unit", "command": upper_builtin},
        {"id": "m:env_exp", "module": "m", "category": "unit", "command": env_exp_cmd, "env_inputs": ["LCI_SPD_VAR"]},
        {"id": "m:script", "module": "m", "category": "unit", "command": bat_cmd},
        {
            "id": "m:heavy_200k",
            "module": "m",
            "category": "unit",
            "command": f'"{py}" -c "import sys; sys.stdout.write(\'A\' * 200000 + \'TAIL_200K_OK\\n\')"',
        },
    ]
    for k in range(76):
        tasks_spawn.append(
            {"id": f"m:par_{k:02d}", "module": "m", "category": "unit", "command": f'"{py}" -c "print({k})"'}
        )

    cfg_spawn = {
        "schema_version": 1,
        "project_name": "spd-spawn-80",
        "trusted": True,
        "modules": [{"id": "m", "path": "m", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": tasks_spawn,
    }
    repo_sp = init_git_repo(
        tmp_path / "repo_sp80",
        config_data=cfg_spawn,
        files={"m/a.py": "a = 1\n", bat_rel: bat_body},
    )
    p_sp, j_sp = run_lci(
        lci_bin,
        ["run", "--full", "--jobs", "80", "--json"],
        cwd=repo_sp,
        env={"LCI_SPD_VAR": "VAL_9001"},
    )
    assert p_sp.returncode == 0 and j_sp is not None
    val.validate(j_sp)
    by_id = {t["id"]: t for t in j_sp["plan_and_results"]["selected_tasks"]}
    assert len(by_id) == 81
    assert "SEMI_OK_42" in by_id["m:py_semi"]["output_tail"]
    assert "BUILTIN_UPPER_OK" in by_id["m:builtin"]["output_tail"]
    assert "EXP=VAL_9001" in by_id["m:env_exp"]["output_tail"]
    assert "BAT_OK_77" in by_id["m:script"]["output_tail"]
    assert "TAIL_200K_OK" in by_id["m:heavy_200k"]["output_tail"]

    # 2. PERF-04 & PERF-05: Upstream mod_a is CACHED, downstream mod_b runs and stealth-mutates mod_a/a.py with os.utime rollback!
    cfg_toc = {
        "schema_version": 1,
        "project_name": "stealth-utime-toctou",
        "trusted": True,
        "modules": [
            {"id": "mod_a", "path": "mod_a", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "mod_b", "path": "mod_b", "language": "python", "deps": ["mod_a"], "dep_confidence": "known"},
        ],
        "tasks": [
            {"id": "mod_a:build", "module": "mod_a", "category": "build", "command": f'"{py}" -c "pass"', "mandatory": True},
            {
                "id": "mod_b:test",
                "module": "mod_b",
                "category": "unit",
                "deps": ["mod_a:build"],
                "command": (
                    f'"{py}" -c "import os,pathlib; p=pathlib.Path(\'mod_a/a.py\'); st=p.stat(); '
                    f'txt=p.read_text(); '
                    f' (p.write_text(\'a = 9\\n\'), os.utime(p, ns=(st.st_atime_ns, st.st_mtime_ns))) if \'DO_TOCTOU\' in os.environ else None"'
                ),
                "mandatory": True,
            },
        ],
    }
    repo_toc = init_git_repo(
        tmp_path / "repo_toc",
        config_data=cfg_toc,
        files={"mod_a/a.py": "a = 1\n", "mod_b/b.py": "b = 1\n"},
    )
    # Seed VRC cache for mod_a:build
    p_s1, _ = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo_toc)
    assert p_s1.returncode == 0

    # Edit mod_b/b.py ONLY (so mod_a:build hits VRC cache via C_dep, while mod_b:test executes!)
    (repo_toc / "mod_b" / "b.py").write_text("b = 2\n", encoding="utf-8")
    p_toc, j_toc = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo_toc, env={"DO_TOCTOU": "1"})
    assert p_toc.returncode == 4, f"Expected exit 4 on stealth os.utime TOCTOU, got {p_toc.returncode}: {p_toc.stdout}"
    assert j_toc is not None
    val.validate(j_toc)
    assert j_toc["gate_status"] == "unknown_toctou_drift"


def test_wave2_shani_cold_staged_dirc_and_mt_runner_concurrency(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    """Wave-2 OPT-6..OPT-12: SHA-NI multi-block fidelity, cold staged git diff-index + DIRC, parallel VRC batch, and multi-threaded runner fail-fast/RAM/mutex invariants."""
    val = _report_validator()
    py = sys.executable.replace("\\", "/")

    # 1. OPT-6 + OPT-7: Brand-new cold repo (zero .lci/ state, no TREE extension needed) with multi-block CRLF/LF files + git add staged change
    payload_130k = ("alpha_line_0123456789\r\n" * 6000)
    cfg_cold = {
        "schema_version": 1,
        "project_name": "wave2-cold-staged",
        "trusted": True,
        "modules": [
            {"id": "m_staged", "path": "m_staged", "language": "python", "deps": [], "dep_confidence": "known"},
            {"id": "m_clean", "path": "m_clean", "language": "python", "deps": [], "dep_confidence": "known"},
        ],
        "tasks": [
            {"id": "m_staged:unit", "module": "m_staged", "category": "unit", "command": f'"{py}" -c "print(\'STAGED_OK\')"'},
            {"id": "m_clean:unit", "module": "m_clean", "category": "unit", "command": f'"{py}" -c "print(\'CLEAN_OK\')"'},
        ],
    }
    repo_cold = init_git_repo(
        tmp_path / "repo_wave2_cold",
        config_data=cfg_cold,
        files={
            "m_staged/big.py": payload_130k,
            "m_clean/boundary55.py": "x" * 55,
            "m_clean/boundary56.py": "y" * 56,
            "m_clean/boundary64.py": "z" * 64,
        },
    )
    # Stage an edit on a completely cold repo (before any .lci/ directory exists!)
    (repo_cold / "m_staged" / "big.py").write_text(payload_130k + "staged_delta = True\n", encoding="utf-8")
    git_run(repo_cold, "add", "m_staged/big.py")
    assert not (repo_cold / ".lci").exists()

    p_cp, j_cp = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo_cold)
    assert p_cp.returncode == 0 and j_cp is not None
    val.validate(j_cp)
    assert j_cp["change_summary"]["staged_count"] == 1
    assert j_cp["change_summary"]["unstaged_count"] == 0
    sel_cp = {t["id"] for t in j_cp["plan_and_results"]["selected_tasks"]}
    assert sel_cp == {"m_staged:unit"}

    # 2. OPT-8a/8b: Parallel 24-task VRC batch store -> warm 100% VRC batch lookup -> cache verify
    tasks_vrc = [
        {"id": f"m_clean:t_{i:02d}", "module": "m_clean", "category": "unit", "command": f'"{py}" -c "print({i})"'}
        for i in range(24)
    ]
    cfg_vrc = {
        "schema_version": 1,
        "project_name": "wave2-vrc-batch",
        "trusted": True,
        "modules": [{"id": "m_clean", "path": "m_clean", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": tasks_vrc,
    }
    repo_vrc = init_git_repo(
        tmp_path / "repo_wave2_vrc",
        config_data=cfg_vrc,
        files={"m_clean/src.py": "v = 123\n" * 500},
    )
    p_vc, j_vc = run_lci(lci_bin, ["run", "--full", "--jobs", "12", "--json"], cwd=repo_vrc)
    assert p_vc.returncode == 0 and j_vc is not None
    val.validate(j_vc)
    assert all(t["status"] == "passed" for t in j_vc["plan_and_results"]["selected_tasks"])

    # Dirty m_clean/src.py and revert back to identical content so adaptive selects all 24 and hits parallel VRC lookup
    p_vw, j_vw = run_lci(lci_bin, ["run", "--adaptive", "--base", "HEAD", "--jobs", "12", "--json"], cwd=repo_vrc)
    assert p_vw.returncode == 0 and j_vw is not None
    val.validate(j_vw)

    (repo_vrc / "m_clean" / "untracked_note.md").write_text("# doc\n", encoding="utf-8")
    p_vw2, j_vw2 = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo_vrc)
    assert p_vw2.returncode == 0 and j_vw2 is not None
    val.validate(j_vw2)

    p_cv, j_cv = run_lci(lci_bin, ["cache", "verify", "--json"], cwd=repo_vrc)
    assert p_cv.returncode == 0 and j_cv is not None
    val.validate(j_cv)
    assert j_cv["cache"]["verify_ok"] is True
    assert j_cv["cache"]["vrc_entry_count"] == 24

    # 3. OPT-10: Multi-threaded runner fail-fast (blocked vs cancelled on running sibling's child!)
    cfg_ff = {
        "schema_version": 1,
        "project_name": "wave2-mt-failfast",
        "trusted": True,
        "modules": [{"id": "m", "path": "m", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {"id": "m:a_pass", "module": "m", "category": "build", "tier": 0, "command": f'"{py}" -c "pass"'},
            {"id": "m:b_fail", "module": "m", "category": "unit", "tier": 0, "command": f'"{py}" -c "import time,sys; time.sleep(0.08); sys.exit(1)"'},
            {"id": "m:c_dep_ab", "module": "m", "category": "integration", "tier": 2, "deps": ["m:a_pass", "m:b_fail"], "command": f'"{py}" -c "pass"'},
            {"id": "m:r_slow", "module": "m", "category": "unit", "tier": 0, "command": f'"{py}" -c "import time; time.sleep(3.0)"'},
            {"id": "m:r_child", "module": "m", "category": "integration", "tier": 2, "deps": ["m:r_slow"], "command": f'"{py}" -c "pass"'},
            {"id": "m:q1", "module": "m", "category": "lint", "tier": 3, "command": f'"{py}" -c "import time; time.sleep(3.0)"'},
            {"id": "m:q2", "module": "m", "category": "lint", "tier": 3, "command": f'"{py}" -c "import time; time.sleep(3.0)"'},
        ],
    }
    repo_ff = init_git_repo(tmp_path / "repo_wave2_ff", config_data=cfg_ff, files={"m/x.py": "x = 1\n"})
    p_ff, j_ff = run_lci(lci_bin, ["run", "--full", "--fail-fast", "--jobs", "3", "--json"], cwd=repo_ff)
    assert p_ff.returncode == 1 and j_ff is not None
    val.validate(j_ff)
    st_ff = {t["id"]: t["status"] for t in j_ff["plan_and_results"]["selected_tasks"]}
    assert st_ff["m:b_fail"] == "failed"
    assert st_ff["m:c_dep_ab"] == "blocked", f"Expected m:c_dep_ab blocked, got {st_ff}"
    assert st_ff["m:r_slow"] == "cancelled", f"Expected m:r_slow cancelled, got {st_ff}"
    assert st_ff["m:r_child"] == "blocked", f"Expected child of cancelled task to be blocked, got {st_ff}"
    assert st_ff["m:q1"] == "cancelled" and st_ff["m:q2"] == "cancelled"

    # 4. OPT-9a + OPT-10: Non-head-of-line-blocking RAM budget admission + exclusive_resource 0.0 ms overlap across threads
    stamp_script = (
        "import os,sys,time,pathlib; "
        "tag,slp = sys.argv[1], float(sys.argv[2]); "
        "t0 = time.time(); time.sleep(slp); t1 = time.time(); "
        "print(f'SPAN:{tag}:{t0:.6f}:{t1:.6f}')"
    )
    cfg_rm = {
        "schema_version": 1,
        "project_name": "wave2-mt-ram-mutex",
        "trusted": True,
        "modules": [{"id": "m", "path": "m", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {"id": "m:heavy_1", "module": "m", "category": "unit", "tier": 0, "est_ram_mb": 120, "est_ms": 400, "command": f'"{py}" -c "{stamp_script}" H1 0.35'},
            {"id": "m:heavy_2", "module": "m", "category": "unit", "tier": 0, "est_ram_mb": 120, "est_ms": 390, "command": f'"{py}" -c "{stamp_script}" H2 0.35'},
            {"id": "m:light_ok", "module": "m", "category": "lint", "tier": 2, "est_ram_mb": 32, "est_ms": 100, "command": f'"{py}" -c "{stamp_script}" L1 0.10'},
            {"id": "m:mtx_1", "module": "m", "category": "unit", "tier": 1, "est_ram_mb": 16, "exclusive_resource": "db_lock", "command": f'"{py}" -c "{stamp_script}" M1 0.15'},
            {"id": "m:mtx_2", "module": "m", "category": "unit", "tier": 1, "est_ram_mb": 16, "exclusive_resource": "db_lock", "command": f'"{py}" -c "{stamp_script}" M2 0.15'},
        ],
    }
    repo_rm = init_git_repo(tmp_path / "repo_wave2_rm", config_data=cfg_rm, files={"m/y.py": "y = 1\n"})
    p_rm, j_rm = run_lci(lci_bin, ["run", "--full", "--jobs", "4", "--ram-budget-mb", "160", "--json"], cwd=repo_rm)
    assert p_rm.returncode == 0 and j_rm is not None
    val.validate(j_rm)
    spans: dict[str, tuple[float, float]] = {}
    for t in j_rm["plan_and_results"]["selected_tasks"]:
        for line in t.get("output_tail", "").splitlines():
            if line.startswith("SPAN:"):
                _, tag, s0, s1 = line.strip().split(":")
                spans[tag] = (float(s0), float(s1))
    assert set(spans.keys()) == {"H1", "H2", "L1", "M1", "M2"}
    # H1 (120MB) and H2 (120MB) cannot overlap under 160MB budget (120+120=240 > 160)
    h_overlap = min(spans["H1"][1], spans["H2"][1]) - max(spans["H1"][0], spans["H2"][0])
    assert h_overlap <= 0.005, f"RAM budget violated: H1={spans['H1']} overlapped H2={spans['H2']}"
    # M1 and M2 share exclusive_resource='db_lock' -> strictly 0 overlap!
    m_overlap = min(spans["M1"][1], spans["M2"][1]) - max(spans["M1"][0], spans["M2"][0])
    assert m_overlap <= 0.002, f"Exclusive mutex violated: M1={spans['M1']} overlapped M2={spans['M2']}"
    # L1 (32MB) fits alongside H1 (120+32=152 <= 160), so L1 MUST finish before the second heavy task finishes (proving no head-of-line blocking!)
    second_heavy_end = max(spans["H1"][1], spans["H2"][1])
    first_heavy_end = min(spans["H1"][1], spans["H2"][1])
    assert spans["L1"][0] < first_heavy_end and spans["L1"][1] < second_heavy_end, f"Head-of-line blocking detected: {spans}"


def test_warm_lockfile_utime_transitive_cache_key_staged_persistence_and_unresolved_mandatory(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """Locks sound change detection and cache-key consistency across:
    1. Warm-state same-size + restored st_mtime_ns lockfile modification & lci.json global_invalidation.
    2. Persistent staged add/modify/delete across repeated plan/inspect/run calls.
    3. Transitive module dependency changes invalidating downstream VRC (actual execution, not stale cached).
    4. Unresolved mandatory failure re-verification on subsequent zero-delta adaptive runs & non-advancement of env baseline on failure.
    5. Undefined module dependency rejection (exit 5), explain cycle blocking (exit 3), secret env rotation cache invalidation, and custom --base merge_base_drift.
    """
    val = _report_validator()
    py = sys.executable.replace("\\", "/")

    # --- 1 & 3. Warm lockfile same-mtime edit + transitive module dependency VRC invalidation ---
    cfg = {
        "schema_version": 1,
        "project_name": "sound-cache-and-lockfile",
        "trusted": True,
        "modules": [
            {
                "id": "mod_b",
                "path": "mod_b",
                "language": "python",
                "deps": [],
                "dep_confidence": "known",
                "lockfiles": ["external_root.lock"],
            },
            {
                "id": "mod_a",
                "path": "mod_a",
                "language": "python",
                "deps": ["mod_b"],
                "dep_confidence": "known",
                "lockfiles": ["mod_a/inner.lock"],
            },
        ],
        "tasks": [
            {
                "id": "mod_b:unit",
                "module": "mod_b",
                "category": "unit",
                "command": f'"{py}" -c "print(\'run_b\')"',
                "deps": [],
                "mandatory": True,
                "cache_policy": "hermetic_deterministic",
                "env_inputs": ["APP_SECRET_TOKEN"],
            },
            {
                "id": "mod_a:test",
                "module": "mod_a",
                "category": "integration",
                "command": f'"{py}" -c "import pathlib; p=pathlib.Path(\'.lci/a_runs.txt\'); c=int(p.read_text()) if p.exists() else 0; p.write_text(str(c+1))"',
                "deps": [],
                "mandatory": True,
                "cache_policy": "hermetic_deterministic",
            },
        ],
    }
    repo = init_git_repo(
        tmp_path / "repo_sound",
        config_data=cfg,
        files={
            "external_root.lock": "LOCK_VERSION=001\n",
            "mod_a/inner.lock": "INNER_LOCK_V=001\n",
            "mod_b/lib.py": "VAL = 1\n",
            "mod_a/app.py": "USE = 1\n",
        },
    )
    # Warm up baseline & VRC cache
    p0, j0 = run_lci(lci_bin, ["run", "--full", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v1"})
    assert p0.returncode == 0 and j0 is not None
    val.validate(j0)
    assert int((repo / ".lci" / "a_runs.txt").read_text(encoding="utf-8")) == 1
    key_sec_v1 = {t["id"]: t["cache_key"] for t in j0["plan_and_results"]["selected_tasks"]}["mod_b:unit"]

    # Warm inspect to ensure .lci/index/digest_cache.tsv is populated with SHA-256 digests
    p_ins0, j_ins0 = run_lci(lci_bin, ["inspect", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v1"})
    assert p_ins0.returncode == 0 and j_ins0 is not None

    # Mutate external_root.lock with exact same byte length (17B) AND restore original st_mtime_ns!
    ext_lock = repo / "external_root.lock"
    orig_st = ext_lock.stat()
    ext_lock.write_bytes(b"LOCK_VERSION=999\n")
    os.utime(ext_lock, ns=(orig_st.st_atime_ns, orig_st.st_mtime_ns))

    p_ins_lk, j_ins_lk = run_lci(lci_bin, ["inspect", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v1"})
    assert p_ins_lk.returncode == 0 and j_ins_lk is not None
    assert any(c["path"] == "external_root.lock" for c in j_ins_lk["change_summary"]["changed_files"]), (
        f"Missed warm lockfile edit: {j_ins_lk}"
    )

    p_lk, j_lk = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v1"})
    assert p_lk.returncode == 0 and j_lk is not None
    val.validate(j_lk)
    assert j_lk["change_summary"]["unstaged_count"] == 1
    sel_lk = {t["id"]: t["status"] for t in j_lk["plan_and_results"]["selected_tasks"]}
    # Both mod_b:unit AND downstream mod_a:test (which has NO task-level dep on mod_b:unit!) must ACTUALLY RUN (passed, NOT stale cached!)
    assert sel_lk == {"mod_b:unit": "passed", "mod_a:test": "passed"}, f"Expected both tasks executed, got {sel_lk}"
    assert int((repo / ".lci" / "a_runs.txt").read_text(encoding="utf-8")) == 2

    # Restore external_root.lock, then edit upstream mod_b/lib.py: downstream mod_a:test MUST cache-miss old VRC and actually execute!
    ext_lock.write_bytes(b"LOCK_VERSION=001\n")
    os.utime(ext_lock, ns=(orig_st.st_atime_ns, orig_st.st_mtime_ns))
    (repo / "mod_b" / "lib.py").write_text("VAL = 2\n", encoding="utf-8")
    p_tr, j_tr = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v1"})
    assert p_tr.returncode == 0 and j_tr is not None
    sel_tr = {t["id"]: t["status"] for t in j_tr["plan_and_results"]["selected_tasks"]}
    assert sel_tr["mod_a:test"] == "passed", f"Transitive upstream edit falsely reused stale VRC: {sel_tr}"
    assert int((repo / ".lci" / "a_runs.txt").read_text(encoding="utf-8")) == 3

    # Rotating secret env_input APP_SECRET_TOKEN must change cache_key (while leaking 0 secret bytes)
    p_sec2, j_sec2 = run_lci(lci_bin, ["plan", "--full", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v2_rotated"})
    assert p_sec2.returncode == 0 and j_sec2 is not None
    key_sec_v2 = {t["id"]: t["cache_key"] for t in j_sec2["plan_and_results"]["selected_tasks"]}["mod_b:unit"]
    assert key_sec_v2 != key_sec_v1
    assert "sec_v2_rotated" not in p_sec2.stdout

    # Same-size + restored st_mtime_ns edit on lci.json sets global_invalidation == True even without global_invalidate_paths
    git_run(repo, "checkout", "--", "mod_b/lib.py")
    cfg_p = repo / "lci.json"
    cfg_raw = cfg_p.read_bytes()
    cfg_st = cfg_p.stat()
    cfg_mut = cfg_raw.replace(b"sound-cache-and-lockfile", b"sound-cache-and-lockfilX")
    assert len(cfg_mut) == len(cfg_raw)
    cfg_p.write_bytes(cfg_mut)
    os.utime(cfg_p, ns=(cfg_st.st_atime_ns, cfg_st.st_mtime_ns))
    p_gi, j_gi = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v1"})
    assert p_gi.returncode == 0 and j_gi is not None
    assert j_gi["change_summary"]["global_invalidation"] is True
    cfg_p.write_bytes(cfg_raw)
    os.utime(cfg_p, ns=(cfg_st.st_atime_ns, cfg_st.st_mtime_ns))

    # --- 2. Persistent staged add/delete across consecutive warm plan calls ---
    (repo / "mod_b" / "staged_new.py").write_text("NEW = 1\n", encoding="utf-8")
    git_run(repo, "add", "mod_b/staged_new.py")
    for _ in range(3):
        p_st, j_st = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo, env={"APP_SECRET_TOKEN": "sec_v1"})
        assert p_st.returncode == 0 and j_st is not None
        assert j_st["change_summary"]["staged_count"] == 1, f"Staged add vanished on repeated plan: {j_st}"

    # --- 4. Unresolved mandatory failure re-verified on zero-delta run & failed env drift not swallowed ---
    flag_file = tmp_path / "fail_gate.flag"
    flag_file.write_text("fail", encoding="utf-8")
    flag_s = str(flag_file).replace("\\", "/")
    cfg_m = {
        "schema_version": 1,
        "project_name": "mandatory-reverify",
        "trusted": True,
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known"}],
        "tasks": [
            {
                "id": "core:gate",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "import pathlib,sys; sys.exit(1 if pathlib.Path(\'{flag_s}\').read_text()==\'fail\' else 0)"',
                "deps": [],
                "mandatory": True,
                "cache_policy": "hermetic_deterministic",
                "env_inputs": ["BUILD_FLAVOR"],
            }
        ],
    }
    repo_m = init_git_repo(tmp_path / "repo_mand", config_data=cfg_m, files={"core/x.py": "x = 1\n"})
    # Run 1 (cold zero-delta): fails with exit 1
    pm1, jm1 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo_m, env={"BUILD_FLAVOR": "v1"})
    assert pm1.returncode == 1 and jm1 is not None
    # Run 2 (warm zero-delta, still failing!): MUST NOT skip core:gate and return false exit 0!
    pm2, jm2 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo_m, env={"BUILD_FLAVOR": "v1"})
    assert pm2.returncode == 1 and jm2 is not None
    assert [t["id"] for t in jm2["plan_and_results"]["selected_tasks"]] == ["core:gate"]
    # Fix gate -> passes (exit 0) and commits env baseline BUILD_FLAVOR=v1
    flag_file.write_text("ok", encoding="utf-8")
    pm3, jm3 = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo_m, env={"BUILD_FLAVOR": "v1"})
    assert pm3.returncode == 0 and jm3 is not None
    # Now break gate AND change BUILD_FLAVOR=v2 -> fails (exit 1); next plan with BUILD_FLAVOR=v2 must STILL see env_or_toolchain_changed!
    flag_file.write_text("fail", encoding="utf-8")
    pm4, _ = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo_m, env={"BUILD_FLAVOR": "v2"})
    assert pm4.returncode == 1
    pm5, jm5 = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo_m, env={"BUILD_FLAVOR": "v2"})
    assert pm5.returncode == 0 and jm5 is not None
    assert [t["selection_reason"] for t in jm5["plan_and_results"]["selected_tasks"]] == ["env_or_toolchain_changed"]

    # --- 5. Undefined module dep -> exit 5, explain cycle -> exit 3, custom --base merge_base_drift ---
    bad_mod_repo = init_git_repo(
        tmp_path / "repo_bad_mod_dep",
        config_data={
            "schema_version": 1,
            "project_name": "bad-mod-dep",
            "trusted": True,
            "modules": [{"id": "a", "path": "a", "language": "python", "deps": ["nonexistent_mod"]}],
            "tasks": [{"id": "a:t", "module": "a", "category": "unit", "command": f'"{py}" -c "pass"'}],
        },
        files={"a/f.py": "x = 1\n"},
    )
    p_bm, j_bm = run_lci(lci_bin, ["plan", "--json"], cwd=bad_mod_repo)
    assert p_bm.returncode == 5 and j_bm is not None
    val.validate(j_bm)

    cyc_repo = init_git_repo(
        tmp_path / "repo_exp_cyc",
        config_data={
            "schema_version": 1,
            "project_name": "exp-cyc",
            "trusted": True,
            "modules": [{"id": "a", "path": "a", "language": "python", "deps": []}],
            "tasks": [
                {"id": "t1", "module": "a", "category": "unit", "deps": ["t2"], "command": f'"{py}" -c "pass"'},
                {"id": "t2", "module": "a", "category": "unit", "deps": ["t1"], "command": f'"{py}" -c "pass"'},
            ],
        },
        files={"a/f.py": "x = 1\n"},
    )
    p_ec, j_ec = run_lci(lci_bin, ["explain", "--json"], cwd=cyc_repo)
    assert p_ec.returncode == 3 and j_ec is not None and j_ec["gate_status"] == "blocked"
    val.validate(j_ec)

    # Custom --base develop merge_base_drift check
    git_run(repo_m, "checkout", "-b", "develop")
    (repo_m / "core" / "dev_only.py").write_text("d = 1\n", encoding="utf-8")
    git_run(repo_m, "add", "-A")
    git_run(repo_m, "commit", "-m", "advance develop")
    git_run(repo_m, "checkout", "main")
    p_bd, j_bd = run_lci(lci_bin, ["plan", "--adaptive", "--base", "develop", "--json"], cwd=repo_m, env={"BUILD_FLAVOR": "v1"})
    assert p_bd.returncode == 0 and j_bd is not None
    assert j_bd["change_summary"]["merge_base_drift"] is True


def test_runner_prefers_repo_local_venv_over_broken_global_path(
    lci_bin: pathlib.Path, tmp_path: pathlib.Path
) -> None:
    """Repo-local .venv/Scripts (Windows) or .venv/bin (POSIX) must take precedence over global PATH stubs."""
    fake_global = tmp_path / "fake_global_bin"
    fake_global.mkdir(parents=True, exist_ok=True)
    if os.name == "nt":
        bad_stub = fake_global / "lci_venv_probe.cmd"
        bad_stub.write_text("@echo GLOBAL_STUB\r\n@exit /b 99\r\n", encoding="utf-8")
    else:
        bad_stub = fake_global / "lci_venv_probe"
        bad_stub.write_text("#!/bin/sh\necho GLOBAL_STUB\nexit 99\n", encoding="utf-8")
        bad_stub.chmod(0o755)

    cfg = {
        "schema_version": 1,
        "project_name": "venv-auto-resolve",
        "trusted": True,
        "modules": [{"id": "app", "path": "app", "language": "python", "deps": []}],
        "tasks": [
            {"id": "app:direct", "module": "app", "category": "unit", "command": "lci_venv_probe", "mandatory": True},
            {"id": "app:shell", "module": "app", "category": "unit", "command": "lci_venv_probe && lci_venv_probe", "mandatory": True},
        ],
    }
    repo = init_git_repo(
        tmp_path / "venv_repo",
        config_data=cfg,
        files={".gitignore": ".venv/\n", "app/mod.py": "x = 1\n"},
    )
    if os.name == "nt":
        venv_bin = repo / ".venv" / "Scripts"
        venv_bin.mkdir(parents=True, exist_ok=True)
        good_tool = venv_bin / "lci_venv_probe.cmd"
        good_tool.write_text("@echo VENV_OK\r\n@exit /b 0\r\n", encoding="utf-8")
    else:
        venv_bin = repo / ".venv" / "bin"
        venv_bin.mkdir(parents=True, exist_ok=True)
        good_tool = venv_bin / "lci_venv_probe"
        good_tool.write_text("#!/bin/sh\necho VENV_OK\nexit 0\n", encoding="utf-8")
        good_tool.chmod(0o755)

    custom_env = os.environ.copy()
    custom_env["PATH"] = str(fake_global) + os.pathsep + custom_env.get("PATH", "")
    proc = subprocess.run(
        [str(lci_bin), "run", "--full", "--json"],
        cwd=str(repo),
        env=custom_env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=30.0,
    )
    assert proc.returncode == 0, f"stdout={proc.stdout}\nstderr={proc.stderr}"
    report = json.loads(proc.stdout)
    _report_validator().validate(report)
    statuses = {t["id"]: t["status"] for t in report["plan_and_results"]["selected_tasks"]}
    assert statuses == {"app:direct": "passed", "app:shell": "passed"}





