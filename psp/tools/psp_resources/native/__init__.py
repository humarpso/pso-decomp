"""Small C helpers for the converters, built with the host compiler on first
use into the directory the pipeline names in PSP_RESOURCES_TOOLS: programs
(TOOLS) run with subprocess, shared libraries (LIBRARIES) loaded with ctypes."""

from __future__ import annotations

import ctypes
import os
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TOOLS = ["adxdec"]
LIBRARIES = {"texconv": [ROOT / "psp" / "src" / "dolphin" / "gx_texture_layout.h"], "musyxconv": []}


def _stale(out: Path, sources: list[Path]) -> bool:
    return not out.exists() or any(out.stat().st_mtime < s.stat().st_mtime for s in sources)


def build_all(out_dir: Path) -> None:
    """Builds every helper whose sources are newer than its binary. Runs in the
    main process before the workers start, so they never race to build."""
    out_dir.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
    jobs = [([HERE / f"{n}.c"], out_dir / n, ["-O2"]) for n in TOOLS]
    jobs += [([HERE / f"{n}.c", *deps], out_dir / f"{n}.so",
              ["-O2", "-shared", "-fPIC", f"-I{ROOT / 'psp' / 'src' / 'dolphin'}"])
             for n, deps in LIBRARIES.items()]
    for sources, out, flags in jobs:
        if not _stale(out, sources):
            continue
        if cc is None:
            raise RuntimeError("no host C compiler (cc) to build the resource helpers")
        subprocess.run([cc, *flags, "-o", str(out), str(sources[0]), "-lm"], check=True)
    os.environ["PSP_RESOURCES_TOOLS"] = str(out_dir)


def tool(name: str) -> str:
    return str(Path(os.environ["PSP_RESOURCES_TOOLS"]) / name)


_libraries: dict[str, ctypes.CDLL] = {}


def library(name: str) -> ctypes.CDLL:
    if name not in _libraries:
        _libraries[name] = ctypes.CDLL(str(Path(os.environ["PSP_RESOURCES_TOOLS"]) / f"{name}.so"))
    return _libraries[name]
