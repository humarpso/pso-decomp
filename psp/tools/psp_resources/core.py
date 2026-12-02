"""The conversion pipeline: every file of the GameCube disc goes through the
converter registered for it and lands in the UMD's USRDIR.

A converter declares which files it takes (fnmatch patterns on the path
relative to the disc's files/), a version, and a function from the file's
bytes to the PSP file's bytes. What it returns says what happened:

  Converted(data)   rewritten for the PSP
  Native()          the game reads the file as it is on the PSP; copied
  Pending(reason)   no converter yet; copied as it is, and the game will
                    misread it until one exists
  Skipped(reason)   copied as it is on purpose (videos, for now)
  Dropped(reason)   not shipped at all (GameCube executables)

Results are cached by the input's SHA-1 and the converter's name and version,
so an unchanged file with an unchanged converter is not converted again. The
report (counts and bytes per converter and status, and the files still
pending) is written next to the cache.

Generators make files of the PSP's own from disc files (the loading picture
the spinner draws, from NowLoading.prs): a name, the sources, a version and a
function from the sources' bytes to the file's. They run after the
conversions, again only when a source or the version changed.
"""

from __future__ import annotations

import fnmatch
import hashlib
import json
import os
import shutil
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable


@dataclass
class Converted:
    data: bytes


@dataclass
class Native:
    pass


@dataclass
class Pending:
    reason: str


@dataclass
class Skipped:
    reason: str


@dataclass
class Dropped:
    reason: str


Result = Converted | Native | Pending | Skipped | Dropped


@dataclass
class Converter:
    name: str
    version: int
    patterns: list[str]
    function: Callable[[str, bytes], Result]
    description: str = ""

    def matches(self, rel: str) -> bool:
        name = rel.lower()
        return any(fnmatch.fnmatchcase(name, p.lower()) for p in self.patterns)


REGISTRY: list[Converter] = []


def converter(name: str, patterns: list[str], version: int = 1, description: str = ""):
    """Registers a converter. The first registered converter whose patterns
    match a file takes it, so specific patterns go before catch-alls."""
    def register(fn: Callable[[str, bytes], Result]):
        REGISTRY.append(Converter(name, version, patterns, fn, description or (fn.__doc__ or "").strip()))
        return fn
    return register


def find_converter(rel: str) -> Converter | None:
    for c in REGISTRY:
        if c.matches(rel):
            return c
    return None


@dataclass
class Generator:
    name: str
    version: int
    sources: list[str]
    function: Callable[[list[bytes]], bytes]


GENERATORS: list[Generator] = []


def generated(name: str, sources: list[str], version: int = 1):
    """Registers a generator of the USRDIR file `name` from disc files."""
    def register(fn: Callable[[list[bytes]], bytes]):
        GENERATORS.append(Generator(name, version, sources, fn))
        return fn
    return register


def _run_generators(src: Path, dst: Path, cache: dict) -> int:
    done = cache.setdefault("generated", {})
    errors = 0
    for g in GENERATORS:
        paths = [src / s for s in g.sources]
        if not all(p.exists() for p in paths):
            print(f"psp_resources: {g.name}: missing sources {g.sources}")
            errors += 1
            continue
        key = f"{g.version}:" + ",".join(_sha1(p) for p in paths)
        out = dst / g.name
        if done.get(g.name) == key and out.exists():
            continue
        try:
            data = g.function([p.read_bytes() for p in paths])
        except Exception as e:
            print(f"psp_resources: {g.name}: {type(e).__name__}: {e}")
            errors += 1
            continue
        out.parent.mkdir(parents=True, exist_ok=True)
        tmp = out.with_name(out.name + ".tmp")
        tmp.write_bytes(data)
        os.replace(tmp, out)
        done[g.name] = key
        print(f"psp_resources: generated {g.name} ({len(data)} bytes)")
    return errors


# ---------------------------------------------------------------------------
# Running
# ---------------------------------------------------------------------------

@dataclass
class Outcome:
    rel: str
    converter: str
    status: str
    reason: str = ""
    in_bytes: int = 0
    out_bytes: int = 0
    cached: bool = False
    error: str = ""


def _sha1(path: Path) -> str:
    h = hashlib.sha1()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


SOURCE_ROOT: Path | None = None


def read_source(rel: str) -> bytes:
    """Another source file, for converters whose input spans two files
    (Text*.pr2 needs its .pr3's pointer list)."""
    return (Path(SOURCE_ROOT) / rel).read_bytes()


def _convert_one(args: tuple[str, str, str]) -> tuple[Outcome, bytes | None]:
    """Runs in a worker process: converts one file, returns the outcome and
    the converted bytes (None when the input is copied or dropped)."""
    global SOURCE_ROOT
    src_root, rel, _ = args
    SOURCE_ROOT = Path(src_root)
    from . import formats  # noqa: F401  (registers the converters in the worker)
    c = find_converter(rel)
    data = (Path(src_root) / rel).read_bytes()
    if c is None:
        return Outcome(rel, "-", "pending", "no converter matches", len(data), len(data)), None
    try:
        result = c.function(rel, data)
    except Exception as e:  # a converter bug must not stop the others
        return Outcome(rel, c.name, "error", "", len(data), len(data), error=f"{type(e).__name__}: {e}"), None
    if isinstance(result, Converted):
        return Outcome(rel, c.name, "converted", "", len(data), len(result.data)), result.data
    if isinstance(result, Native):
        return Outcome(rel, c.name, "native", "", len(data), len(data)), None
    if isinstance(result, Pending):
        return Outcome(rel, c.name, "pending", result.reason, len(data), len(data)), None
    if isinstance(result, Skipped):
        return Outcome(rel, c.name, "skipped", result.reason, len(data), len(data)), None
    return Outcome(rel, c.name, "dropped", result.reason, len(data), 0), None


def run(src: Path, dst: Path, cache_path: Path, jobs: int, verbose: bool = False) -> int:
    from . import formats  # noqa: F401
    from . import native

    native.build_all(cache_path.parent / "psp_resources_tools")

    t0 = time.time()
    rels = sorted(p.relative_to(src).as_posix() for p in src.rglob("*") if p.is_file())
    try:
        cache = json.loads(cache_path.read_text())
    except (OSError, ValueError):
        cache = {}
    if cache.get("schema") != 1:
        cache = {"schema": 1, "files": {}}
    entries: dict = cache["files"]

    outcomes: list[Outcome] = []
    todo: list[tuple[str, str, str]] = []
    for rel in rels:
        c = find_converter(rel)
        key = f"{c.name}:{c.version}" if c else "-"
        digest = _sha1(src / rel)
        entry = entries.get(rel)
        out = dst / rel
        if (entry and entry["sha1"] == digest and entry["converter"] == key
                and (entry["status"] == "dropped" or (out.exists() and out.stat().st_size == entry["out_bytes"]))):
            o = Outcome(**{k: v for k, v in entry["outcome"].items()})
            o.cached = True
            outcomes.append(o)
        else:
            todo.append((str(src), rel, digest))

    digests = {rel: d for _, rel, d in todo}
    if todo:
        with ProcessPoolExecutor(max_workers=jobs) as pool:
            for outcome, data in pool.map(_convert_one, todo, chunksize=4):
                rel = outcome.rel
                out = dst / rel
                out.parent.mkdir(parents=True, exist_ok=True)
                if outcome.status == "dropped" or outcome.status == "error":
                    if out.exists():
                        out.unlink()
                elif data is not None:
                    tmp = out.with_name(out.name + ".tmp")
                    tmp.write_bytes(data)
                    os.replace(tmp, out)
                else:
                    shutil.copy2(src / rel, out)
                if verbose:
                    print(f"  {outcome.status:9} {outcome.converter:14} {rel}")
                if outcome.status != "error":
                    c = find_converter(rel)
                    entries[rel] = {"sha1": digests[rel], "converter": f"{c.name}:{c.version}" if c else "-",
                                    "status": outcome.status, "out_bytes": outcome.out_bytes,
                                    "outcome": outcome.__dict__}
                outcomes.append(outcome)

    generator_errors = _run_generators(src, dst, cache)

    # Files that are no longer on the disc side are no longer shipped.
    for rel in list(entries):
        if rel not in digests and not (src / rel).exists():
            entries.pop(rel)
            if (dst / rel).exists():
                (dst / rel).unlink()

    cache_path.parent.mkdir(parents=True, exist_ok=True)
    cache_path.write_text(json.dumps(cache, indent=1, sort_keys=True))
    report_path = cache_path.with_name("psp_resources_report.json")
    errors = write_report(outcomes, report_path)
    converted_now = sum(1 for o in outcomes if not o.cached)
    print(f"psp_resources: {len(outcomes)} files ({converted_now} processed, "
          f"{len(outcomes) - converted_now} cached) in {time.time() - t0:.1f}s; report: {report_path}")
    return 1 if errors or generator_errors else 0


def write_report(outcomes: list[Outcome], path: Path) -> int:
    summary: dict[str, dict[str, dict[str, int]]] = {}
    for o in outcomes:
        s = summary.setdefault(o.converter, {}).setdefault(o.status, {"files": 0, "bytes": 0})
        s["files"] += 1
        s["bytes"] += o.in_bytes
    pending = sorted({(o.converter, o.reason) for o in outcomes if o.status == "pending"})
    errors = [o for o in outcomes if o.status == "error"]
    report = {
        "summary": summary,
        "pending": [{"converter": c, "reason": r,
                     "files": sorted(o.rel for o in outcomes
                                     if o.status == "pending" and o.converter == c and o.reason == r)}
                    for c, r in pending],
        "errors": [{"file": o.rel, "converter": o.converter, "error": o.error} for o in errors],
    }
    path.write_text(json.dumps(report, indent=1))

    totals: dict[str, list[int]] = {}
    for o in outcomes:
        t = totals.setdefault(o.status, [0, 0])
        t[0] += 1
        t[1] += o.in_bytes
    line = ", ".join(f"{s} {n} ({b / (1 << 20):.0f} MiB)" for s, (n, b) in sorted(totals.items()))
    print(f"psp_resources: {line}")
    for o in errors:
        print(f"psp_resources: error in {o.rel} ({o.converter}): {o.error}", file=sys.stderr)
    return len(errors)
