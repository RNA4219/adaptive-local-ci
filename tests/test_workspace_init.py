"""Tests for deterministic real-world workspace and manifest auto-analysis (`lci init`)."""
from __future__ import annotations

import json
import pathlib

from conftest import init_git_repo, run_lci


def test_init_cargo_virtual_workspace_glob_and_path_deps(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    repo = init_git_repo(
        tmp_path / "cargo_ws",
        files={
            "Cargo.toml": (
                "[workspace]\n"
                'resolver = "2"\n'
                'members = ["crates/*"]\n'
                'exclude = ["crates/legacy"]\n'
            ),
            "Cargo.lock": "# lock\n",
            "crates/core/Cargo.toml": (
                "[package]\n"
                'name = "my-core"\n'
                'version = "0.1.0"\n'
            ),
            "crates/core/src/lib.rs": "pub fn v() -> i32 { 1 }\n",
            "crates/cli/Cargo.toml": (
                "[package]\n"
                'name = "my-cli"\n'
                'version = "0.1.0"\n'
                "[dependencies]\n"
                'my-core = { path = "../core" }\n'
            ),
            "crates/cli/src/main.rs": "fn main() {}\n",
            "crates/legacy/Cargo.toml": (
                "[package]\n"
                'name = "my-legacy"\n'
                'version = "0.1.0"\n'
            ),
            "crates/legacy/src/lib.rs": "",
        },
    )
    p, j = run_lci(lci_bin, ["init", "--json"], cwd=repo)
    assert p.returncode == 0 and j is not None
    cfg = json.loads((repo / "lci.json").read_text(encoding="utf-8"))
    mods = {m["id"]: m for m in cfg["modules"]}
    assert "my-core" in mods and "my-cli" in mods
    assert "my-legacy" not in mods
    assert "root" not in mods, f"Virtual workspace must not emit spurious root module: {mods.keys()}"
    assert mods["my-cli"]["deps"] == ["my-core"]
    assert mods["my-cli"]["dep_confidence"] == "known"
    cmds = {t["id"]: t["command"] for t in cfg["tasks"]}
    assert cmds["my-core:unit"] == "cargo test -p my-core"
    assert cmds["my-cli:check"] == "cargo check -p my-cli"

    # Verify transitive impact selection works immediately on generated lci.json
    (repo / "crates" / "core" / "src" / "lib.rs").write_text("pub fn v() -> i32 { 2 }\n", encoding="utf-8")
    pp, jp = run_lci(lci_bin, ["plan", "--adaptive", "--json"], cwd=repo)
    assert pp.returncode == 0 and jp is not None
    sel_ids = {t["id"] for t in jp["plan_and_results"]["selected_tasks"]}
    assert {"my-core:unit", "my-cli:unit"}.issubset(sel_ids)


def test_init_pnpm_workspace_yaml_and_cross_package_deps(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    repo = init_git_repo(
        tmp_path / "pnpm_ws",
        files={
            "pnpm-workspace.yaml": "packages:\n  - 'packages/*'\n  - '!packages/ignored'\n",
            "pnpm-lock.yaml": "lockfileVersion: '9.0'\n",
            "packages/shared/package.json": json.dumps(
                {
                    "name": "@acme/shared",
                    "scripts": {"build": "tsc -b", "test": "vitest run"},
                }
            ),
            "packages/shared/tsconfig.json": "{}\n",
            "packages/shared/src/index.ts": "export const x = 1;\n",
            "packages/web/package.json": json.dumps(
                {
                    "name": "@acme/web",
                    "dependencies": {"@acme/shared": "workspace:*"},
                    "scripts": {"typecheck": "tsc --noEmit", "test": "vitest run"},
                }
            ),
            "packages/web/tsconfig.json": "{}\n",
            "packages/web/src/app.ts": "export const y = 2;\n",
            "packages/ignored/package.json": json.dumps({"name": "@acme/ignored", "scripts": {"test": "echo no"}}),
        },
    )
    p, j = run_lci(lci_bin, ["init", "--json"], cwd=repo)
    assert p.returncode == 0 and j is not None
    cfg = json.loads((repo / "lci.json").read_text(encoding="utf-8"))
    mods = {m["id"]: m for m in cfg["modules"]}
    assert "acme-shared" in mods and "acme-web" in mods
    assert "acme-ignored" not in mods
    assert mods["acme-shared"]["language"] == "typescript"
    assert mods["acme-web"]["deps"] == ["acme-shared"]
    assert mods["acme-web"]["dep_confidence"] == "known"
    cmds = {t["id"]: t["command"] for t in cfg["tasks"]}
    assert cmds["acme-shared:build"] == "pnpm run build"
    assert cmds["acme-shared:unit"] == "pnpm test"
    assert cmds["acme-web:typecheck"] == "pnpm run typecheck"
    assert cmds["acme-web:unit"] == "pnpm test"


def test_init_go_work_multi_module_graph(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    repo = init_git_repo(
        tmp_path / "go_ws",
        files={
            "go.work": "go 1.22\n\nuse (\n\t./pkg/mathx\n\t./cmd/calc\n)\n",
            "pkg/mathx/go.mod": "module example.com/ws/mathx\n\ngo 1.22\n",
            "pkg/mathx/add.go": "package mathx\nfunc Add(a, b int) int { return a + b }\n",
            "cmd/calc/go.mod": (
                "module example.com/ws/calc\n\ngo 1.22\n\n"
                "require example.com/ws/mathx v0.0.0\n"
            ),
            "cmd/calc/main.go": "package main\nfunc main() {}\n",
        },
    )
    p, j = run_lci(lci_bin, ["init", "--json"], cwd=repo)
    assert p.returncode == 0 and j is not None
    cfg = json.loads((repo / "lci.json").read_text(encoding="utf-8"))
    mods = {m["id"]: m for m in cfg["modules"]}
    assert "mathx" in mods and "calc" in mods
    assert mods["calc"]["deps"] == ["mathx"]
    assert mods["calc"]["dep_confidence"] == "known"


def test_init_uv_python_workspace_and_makefile_cmake_targets(lci_bin: pathlib.Path, tmp_path: pathlib.Path) -> None:
    uv_repo = init_git_repo(
        tmp_path / "uv_ws",
        files={
            "pyproject.toml": (
                "[project]\nname = \"ws-root\"\nversion = \"0.1.0\"\n"
                "[tool.uv.workspace]\nmembers = [\"libs/*\"]\n"
            ),
            "uv.lock": "version = 1\n",
            "libs/corelib/pyproject.toml": "[project]\nname = \"corelib\"\nversion = \"0.1.0\"\n",
            "libs/corelib/corelib.py": "VAL = 1\n",
            "libs/service/pyproject.toml": (
                "[project]\nname = \"service\"\nversion = \"0.1.0\"\n"
                "dependencies = [\"corelib>=0.1\"]\n"
            ),
            "libs/service/app.py": "VAL = 2\n",
        },
    )
    p1, _ = run_lci(lci_bin, ["init", "--json"], cwd=uv_repo)
    assert p1.returncode == 0
    cfg = json.loads((uv_repo / "lci.json").read_text(encoding="utf-8"))
    mods = {m["id"]: m for m in cfg["modules"]}
    assert mods["service"]["deps"] == ["corelib"]
    assert mods["service"]["dep_confidence"] == "known"
    cmds = {t["id"]: t["command"] for t in cfg["tasks"]}
    assert cmds["corelib:unit"] == "uv run pytest"

    # Makefile with check: and lint: targets (no test: target) + CMake without enable_testing
    mk_repo = init_git_repo(
        tmp_path / "mk_custom",
        files={
            "Makefile": "build:\n\t@echo build\ncheck:\n\t@echo check\nlint:\n\t@echo lint\n",
            "subcmake/CMakeLists.txt": "cmake_minimum_required(VERSION 3.16)\nproject(NoTests C)\n",
        },
    )
    p2, _ = run_lci(lci_bin, ["init", "--json"], cwd=mk_repo)
    assert p2.returncode == 0
    cfg2 = json.loads((mk_repo / "lci.json").read_text(encoding="utf-8"))
    cmds2 = [t["command"] for t in cfg2["tasks"]]
    assert "make build" in cmds2 and "make check" in cmds2 and "make lint" in cmds2
    assert "make test" not in cmds2
    assert not any("ctest" in c for c in cmds2), f"CMake without enable_testing must not emit ctest: {cmds2}"
