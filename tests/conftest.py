from __future__ import annotations

import json
import os
import pathlib
import shutil
import subprocess
import sys
from typing import Any

import pytest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD_SCRIPT = REPO_ROOT / "scripts" / "build.py"
BIN_NAME = "lci.exe" if os.name == "nt" else "lci"
LCI_BIN = REPO_ROOT / "bin" / BIN_NAME


def make_tool_env(extra: dict[str, str] | None = None) -> dict[str, str]:
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    prefix_dirs: list[str] = [str(pathlib.Path(sys.executable).parent)]
    if os.name == "nt" and os.environ.get("ProgramFiles"):
        w64_bin = pathlib.Path(os.environ["ProgramFiles"]) / "w64devkit" / "bin"
        if w64_bin.exists():
            prefix_dirs.append(str(w64_bin))
    env["PATH"] = os.pathsep.join(prefix_dirs) + os.pathsep + env.get("PATH", "")
    if extra:
        env.update(extra)
    return env


def _binary_is_stale() -> bool:
    if not LCI_BIN.exists():
        return True
    bin_mtime = LCI_BIN.stat().st_mtime
    for pat in ("src/*.c", "include/*.h"):
        for src in REPO_ROOT.glob(pat):
            if src.stat().st_mtime > bin_mtime:
                return True
    return False


@pytest.fixture(scope="session")
def lci_bin() -> pathlib.Path:
    if _binary_is_stale():
        res = subprocess.run(
            [sys.executable, str(BUILD_SCRIPT)],
            cwd=str(REPO_ROOT),
            env=make_tool_env(),
            capture_output=True,
            text=True,
        )
        assert res.returncode == 0, f"build.py failed:\n{res.stdout}\n{res.stderr}"
    assert LCI_BIN.exists(), f"Expected binary at {LCI_BIN}"
    return LCI_BIN


def run_lci(
    lci_bin_path: pathlib.Path,
    args: list[str],
    cwd: pathlib.Path,
    env: dict[str, str] | None = None,
    timeout: float = 60.0,
) -> tuple[subprocess.CompletedProcess[str], dict[str, Any] | None]:
    proc = subprocess.run(
        [str(lci_bin_path), *args],
        cwd=str(cwd),
        env=make_tool_env(env),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    parsed: dict[str, Any] | None = None
    if "--json" in args and proc.stdout.strip():
        parsed = json.loads(proc.stdout)
    return proc, parsed


def git_run(repo_dir: pathlib.Path, *git_args: str) -> str:
    res = subprocess.run(
        ["git", *git_args],
        cwd=str(repo_dir),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=True,
    )
    return res.stdout.strip()


def init_git_repo(
    repo_dir: pathlib.Path,
    config_data: dict[str, Any] | None = None,
    files: dict[str, str] | None = None,
    commit_msg: str = "initial commit",
) -> pathlib.Path:
    repo_dir.mkdir(parents=True, exist_ok=True)
    git_run(repo_dir, "init", "-b", "main")
    git_run(repo_dir, "config", "user.name", "LCI Test")
    git_run(repo_dir, "config", "user.email", "lci-test@example.com")
    git_run(repo_dir, "config", "core.autocrlf", "false")

    if files:
        for rel, content in files.items():
            fp = repo_dir / rel
            fp.parent.mkdir(parents=True, exist_ok=True)
            fp.write_text(content, encoding="utf-8")

    if config_data is not None:
        (repo_dir / "lci.json").write_text(json.dumps(config_data, indent=2), encoding="utf-8")

    git_run(repo_dir, "add", "-A")
    git_run(repo_dir, "commit", "-m", commit_msg)
    return repo_dir


@pytest.fixture
def temp_git_repo(tmp_path: pathlib.Path):
    def _factory(
        name: str = "repo",
        config_data: dict[str, Any] | None = None,
        files: dict[str, str] | None = None,
    ) -> pathlib.Path:
        return init_git_repo(tmp_path / name, config_data=config_data, files=files)

    return _factory
