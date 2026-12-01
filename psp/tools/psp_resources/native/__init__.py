"""Small C helpers for the converters, built with the host compiler on first
use into the directory the pipeline names in PSP_RESOURCES_TOOLS."""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOLS = ["adxdec"]


def build_all(out_dir: Path) -> None:
    """Builds every helper whose source is newer than its binary. Runs in the
    main process before the workers start, so they never race to build."""
    out_dir.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
    for name in TOOLS:
        src = HERE / f"{name}.c"
        exe = out_dir / name
        if exe.exists() and exe.stat().st_mtime >= src.stat().st_mtime:
            continue
        if cc is None:
            raise RuntimeError("no host C compiler (cc) to build the resource helpers")
        subprocess.run([cc, "-O2", "-o", str(exe), str(src), "-lm"], check=True)
    os.environ["PSP_RESOURCES_TOOLS"] = str(out_dir)


def tool(name: str) -> str:
    return str(Path(os.environ["PSP_RESOURCES_TOOLS"]) / name)
