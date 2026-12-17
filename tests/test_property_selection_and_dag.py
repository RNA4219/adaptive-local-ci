from __future__ import annotations

import json
import pathlib
import random
import sys
from collections import deque

from conftest import init_git_repo, run_lci


def _build_random_dag_config(seed: int, num_mods: int, *, force_cycle: bool = False) -> tuple[dict, dict[str, list[str]], dict[str, str]]:
    rng = random.Random(seed)
    py = sys.executable.replace("\\", "/")

    mod_ids = [f"m{i:02d}" for i in range(num_mods)]
    mod_deps: dict[str, list[str]] = {m: [] for m in mod_ids}
    for i in range(1, num_mods):
        candidates = mod_ids[:i]
        k = rng.randint(0, min(3, len(candidates)))
        mod_deps[mod_ids[i]] = sorted(rng.sample(candidates, k))

    if force_cycle and num_mods >= 2:
        # Introduce a cycle m00 -> m{last} (while m{last} or chain reaches m00)
        mod_deps[mod_ids[num_mods - 1]] = sorted(set(mod_deps[mod_ids[num_mods - 1]]) | {mod_ids[0]})
        mod_deps[mod_ids[0]] = sorted(set(mod_deps[mod_ids[0]]) | {mod_ids[num_mods - 1]})

    modules = []
    tasks = []
    files: dict[str, str] = {}
    for m in mod_ids:
        modules.append({
            "id": m,
            "path": f"mods/{m}",
            "language": "python",
            "deps": mod_deps[m],
            "dep_confidence": "known",
            "lockfiles": [],
            "build_files": [],
        })
        files[f"mods/{m}/src.py"] = f"VALUE_{m} = {seed}\n"
        task_deps = [f"{d}:unit" for d in mod_deps[m]]
        if force_cycle and m == mod_ids[0]:
            task_deps.append(f"{mod_ids[num_mods - 1]}:unit")
        tasks.append({
            "id": f"{m}:unit",
            "module": m,
            "category": "unit",
            "command": f'"{py}" -c "print(\'{m}\')"',
            "workdir": ".",
            "deps": task_deps,
            "mandatory": True,
            "tier": 1 if rng.random() < 0.8 else 2,
            "cache_policy": "hermetic_deterministic",
            "supported_os": ["windows", "linux", "macos"],
            "est_ms": rng.randint(10, 80),
            "est_ram_mb": 32,
        })

    cfg = {
        "schema_version": 1,
        "project_name": f"prop-dag-{seed}",
        "trusted": True,
        "budgets": {
            "max_parallel_jobs": 4,
            "max_ram_mb": 4096,
            "min_free_disk_mb": 64,
            "max_cache_mb": 32,
            "max_journal_mb": 8,
            "default_timeout_ms": 15000,
        },
        "global_invalidate_paths": ["lci.json"],
        "modules": modules,
        "tasks": tasks,
    }
    return cfg, mod_deps, files


def _reverse_dep_closure(mod_deps: dict[str, list[str]], changed_mod: str) -> set[str]:
    rdeps: dict[str, list[str]] = {m: [] for m in mod_deps}
    for m, deps in mod_deps.items():
        for d in deps:
            rdeps[d].append(m)
    visited = {changed_mod}
    q = deque([changed_mod])
    while q:
        cur = q.popleft()
        for nxt in rdeps[cur]:
            if nxt not in visited:
                visited.add(nxt)
                q.append(nxt)
    return visited


def test_property_30_random_dags_topo_and_sound_closure(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    for seed in range(1, 31):
        rng = random.Random(seed)
        num_mods = rng.randint(4, 10)
        cfg, mod_deps, files = _build_random_dag_config(seed, num_mods, force_cycle=False)

        repo = init_git_repo(tmp_path / f"dag_{seed}", config_data=cfg, files=files)

        # (a) Verify topological ordering in lci graph --json
        pg, jg = run_lci(lci_bin, ["graph", "--format", "json", "--json"], cwd=repo)
        assert pg.returncode == 0
        assert jg is not None and jg["graph"]["has_cycle"] is False
        topo = jg["graph"]["topo_order"]
        pos = {tid: idx for idx, tid in enumerate(topo)}
        assert len(pos) == len(cfg["tasks"])
        for t in cfg["tasks"]:
            for dep in t["deps"]:
                assert pos[dep] < pos[t["id"]], f"Seed {seed}: parent {dep} scheduled after child {t['id']}"

        # (c) Mutate a random module and verify Adaptive selection is a superset of causal rdep closure
        mut_mod = rng.choice([m["id"] for m in cfg["modules"]])
        (repo / f"mods/{mut_mod}/src.py").write_text(f"VALUE_{mut_mod} = {seed + 999}\n", encoding="utf-8")

        expected_mods = _reverse_dep_closure(mod_deps, mut_mod)
        expected_tasks = {f"{m}:unit" for m in expected_mods}

        pp, jp = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo)
        assert pp.returncode == 0
        assert jp is not None
        selected_ids = {t["id"] for t in jp["plan_and_results"]["selected_tasks"]}
        missed = expected_tasks - selected_ids
        assert not missed, f"Seed {seed}, mutated {mut_mod}: missed affected tasks {missed}"


def test_property_cycles_fail_closed_exit_3(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    for seed in range(100, 110):
        cfg, _, files = _build_random_dag_config(seed, 5, force_cycle=True)
        repo = init_git_repo(tmp_path / f"cycle_{seed}", config_data=cfg, files=files)

        pp, jp = run_lci(lci_bin, ["plan", "--json"], cwd=repo)
        assert pp.returncode == 3
        assert jp is not None and jp["gate_status"] == "blocked"

        pr, jr = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo)
        assert pr.returncode == 3
        assert jr is not None and jr["gate_status"] == "blocked"


def test_secret_env_vars_never_leak_into_vrc_or_json(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    secrets = {
        "API_TOKEN": "SENTINEL_API_TOKEN_DO_NOT_LEAK_9182",
        "DB_PASSWORD": "SENTINEL_DB_PASSWORD_DO_NOT_LEAK_7364",
        "AWS_SECRET_KEY": "SENTINEL_AWS_SECRET_DO_NOT_LEAK_5510",
    }
    cfg = {
        "schema_version": 1,
        "project_name": "secret-hygiene",
        "trusted": True,
        "budgets": {"max_parallel_jobs": 1, "max_ram_mb": 1024, "min_free_disk_mb": 64, "max_cache_mb": 16, "max_journal_mb": 8, "default_timeout_ms": 10000},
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
                "est_ms": 20,
                "est_ram_mb": 32,
                "env_inputs": ["API_TOKEN", "DB_PASSWORD", "AWS_SECRET_KEY"],
            }
        ],
    }
    repo = init_git_repo(tmp_path / "secret_repo", config_data=cfg, files={"core/x.py": "x = 1\n"})
    pr, jr = run_lci(lci_bin, ["run", "--adaptive", "--json"], cwd=repo, env=secrets)
    assert pr.returncode == 0
    assert jr is not None

    for val in secrets.values():
        assert val not in pr.stdout
        assert val not in pr.stderr

    lci_dir = repo / ".lci"
    for fp in lci_dir.rglob("*"):
        if fp.is_file():
            raw = fp.read_bytes()
            for val in secrets.values():
                assert val.encode("utf-8") not in raw, f"Secret leaked into {fp}"


def test_plan_only_never_executes_commands_canary(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    py = sys.executable.replace("\\", "/")
    canary = tmp_path / "canary_trap.txt"
    canary_str = str(canary).replace("\\", "/")
    cfg = {
        "schema_version": 1,
        "project_name": "plan-canary",
        "trusted": True,
        "budgets": {"max_parallel_jobs": 2, "max_ram_mb": 1024, "min_free_disk_mb": 64, "max_cache_mb": 16, "max_journal_mb": 8, "default_timeout_ms": 10000},
        "global_invalidate_paths": ["lci.json"],
        "modules": [{"id": "core", "path": "core", "language": "python", "deps": [], "dep_confidence": "known", "lockfiles": [], "build_files": []}],
        "tasks": [
            {
                "id": "core:unit",
                "module": "core",
                "category": "unit",
                "command": f'"{py}" -c "open(\'{canary_str}\', \'w\').write(\'EXECUTED\')"',
                "workdir": ".",
                "deps": [],
                "mandatory": True,
                "tier": 1,
                "cache_policy": "hermetic_deterministic",
                "supported_os": ["windows", "linux", "macos"],
                "est_ms": 20,
                "est_ram_mb": 32,
            }
        ],
    }
    repo = init_git_repo(tmp_path / "canary_repo", config_data=cfg, files={"core/x.py": "x = 1\n"})
    (repo / "core/x.py").write_text("x = 2\n", encoding="utf-8")

    for args in (
        ["plan", "--adaptive", "--json"],
        ["plan", "--fast", "--json"],
        ["plan", "--full", "--json"],
        ["plan", "--audit", "--json"],
        ["inspect", "--json"],
        ["explain", "--json"],
        ["graph", "--json"],
    ):
        proc, _ = run_lci(lci_bin, args, cwd=repo)
        assert proc.returncode == 0
        assert not canary.exists(), f"{args} executed target command!"
