#!/usr/bin/env python3
"""Cross-platform zero-dependency build helper for adaptive-local-ci (lci)."""
from __future__ import annotations

import os
import pathlib
import shutil
import subprocess
import sys
import time

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
SRCS = [
    "src/core_base.c",
    "src/project_analyzer.c",
    "src/change_detector.c",
    "src/journal_and_cache.c",
    "src/impact_and_selector.c",
    "src/dag_and_scheduler.c",
    "src/runner.c",
    "src/cli_main.c",
]


def find_cc() -> str:
    if os.environ.get("CC"):
        return os.environ["CC"]
    for c in ("gcc", "clang", "cc"):
        found = shutil.which(c)
        if found:
            return found
    if os.name == "nt":
        pf = os.environ.get("ProgramFiles", "")
        if pf:
            cand = pathlib.Path(pf) / "w64devkit" / "bin" / "gcc.exe"
            if cand.exists():
                return str(cand)
    raise RuntimeError("No C11 compiler (gcc/clang/cc) found in CC or PATH.")


def main() -> int:
    cc = find_cc()
    bin_dir = REPO_ROOT / "bin"
    bin_dir.mkdir(parents=True, exist_ok=True)
    default_out = bin_dir / ("lci.exe" if os.name == "nt" else "lci")
    out_bin = pathlib.Path(sys.argv[2]).resolve() if len(sys.argv) >= 3 and sys.argv[1] == "--out" else default_out
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    tmp_bin = out_bin.with_name(f"{out_bin.stem}.tmp.{os.getpid()}{out_bin.suffix}")

    cmd = [
        cc,
        "-std=c11",
        "-O3",
        *([] if sys.platform == "darwin" else ["-s"]),
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wformat=2",
        "-Wshadow",
        f"-I{REPO_ROOT / 'include'}",
        *(str(REPO_ROOT / s) for s in SRCS),
        "-o",
        str(tmp_bin),
    ]
    if os.name != "nt":
        cmd.extend(["-lpthread", "-lm"])

    env = os.environ.copy()
    cc_dir = str(pathlib.Path(cc).parent)
    env["PATH"] = f"{cc_dir}{os.pathsep}{env.get('PATH', '')}"

    t0 = time.perf_counter()
    res = subprocess.run(cmd, cwd=str(REPO_ROOT), env=env, capture_output=True, text=True)
    dt_ms = (time.perf_counter() - t0) * 1000.0
    if res.returncode != 0:
        tmp_bin.unlink(missing_ok=True)
        sys.stderr.write(res.stderr)
        sys.stderr.write(res.stdout)
        return res.returncode

    try:
        os.replace(tmp_bin, out_bin)
    except PermissionError:
        if os.name == "nt" and out_bin.exists():
            old_bin = out_bin.with_name(f"{out_bin.stem}.old.{os.getpid()}{out_bin.suffix}")
            os.rename(out_bin, old_bin)
            os.replace(tmp_bin, out_bin)
            try:
                old_bin.unlink(missing_ok=True)
            except OSError:
                pass
        else:
            raise

    sz_kb = out_bin.stat().st_size / 1024.0
    print(f"Built {out_bin} ({sz_kb:.1f} KB) in {dt_ms:.1f} ms with 0 warnings.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
