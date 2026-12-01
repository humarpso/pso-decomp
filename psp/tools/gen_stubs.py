#!/usr/bin/env python3
"""Writes psp/stubs/: a stub for every function and variable the game code
references that nothing in the PSP build defines.

The symbols come from the compiled objects: undefined in the game objects,
minus what the game objects, psp/src/ and the PSP toolchain libraries define.
Each one is looked up in the headers that declare it, and the stub gets that
exact signature, so implementing it means filling in its body:

  libs/dolphin/include/dolphin/  -> psp/stubs/dolphin/<library>.cpp
  include/pso/network/           -> psp/stubs/avetcp/<header>.cpp
  anything else under include/   -> psp/stubs/game/<header>.cpp

A stub logs its name the first time it runs (PSP_UNIMPLEMENTED) and returns
zero. To implement a function, write it under psp/src/ (pspGu, pspCtrl,
pspnet, ...), build, and run this again: the stub disappears.

Usage (after building once with cmake --build build/psp):
  python3 psp/tools/gen_stubs.py build/psp
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from collections import defaultdict
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent.parent


STUBS = ROOT / "psp" / "stubs"


DOLPHIN_INCLUDE = ROOT / "libs" / "dolphin" / "include"


GAME_INCLUDE = ROOT / "include"


GAME_SRC = ROOT / "src"


HEADER_ROOTS = [
    (DOLPHIN_INCLUDE, ["dolphin"], "*.h"),
    (GAME_INCLUDE, ["pso", "musyx"], "*.h"),
    # Last: prototypes the game sources write themselves.
    (GAME_SRC, ["pso", "musyx"], "*.c*"),
]
# Which Dolphin SDK library a function belongs to, for prototypes found in game sources.


SDK_PREFIXES = [("PSMTX", "mtx"), ("C_MTX", "mtx"), ("PSVEC", "mtx"), ("CARD", "card"), ("DVD", "dvd"),
                ("PAD", "pad"), ("GBA", "gba"), ("DSP", "dsp"), ("EXI", "exi"), ("ARQ", "ar"), ("AR", "ar"),
                ("AI", "ai"), ("GX", "gx"), ("VI", "vi"), ("SI", "si"), ("OS", "os")]


PSPDEV = Path(os.environ.get("PSPDEV", "/opt/pspdev"))


NM = PSPDEV / "bin" / "psp-nm"


def nm(paths: list[Path], *flags: str) -> list[tuple[str, str]]:
    """(type, symbol) for every symbol line psp-nm prints."""
    out: list[tuple[str, str]] = []
    for i in range(0, len(paths), 200):
        res = subprocess.run([str(NM), "-P", *flags, *map(str, paths[i:i + 200])],
                             capture_output=True, text=True)
        for line in res.stdout.splitlines():
            parts = line.split()
            if len(parts) >= 2 and not line.endswith(":"):
                out.append((parts[1], parts[0]))
    return out


def toolchain_libraries(build: Path) -> list[Path]:
    """The libraries the executable links: newlib, libstdc++, libgcc and the pspsdk ones."""
    gcc = PSPDEV / "bin" / "psp-gcc"
    libgcc = Path(subprocess.run([str(gcc), "-print-libgcc-file-name"],
                                 capture_output=True, text=True).stdout.strip())
    libs = [libgcc]
    for d in (PSPDEV / "psp" / "lib", PSPDEV / "psp" / "sdk" / "lib"):
        libs += sorted(d.glob("*.a"))
    return [p for p in libs if p.exists()]

# Symbols the linker or the startup files provide.


LINKER_PROVIDED = {"__dso_handle", "_gp", "_end", "__bss_start", "_ftext", "_fdata"}


def build_objects(build: Path, target_dir: str) -> list[Path]:
    """The objects build.ninja builds for one target (stale objects of removed sources left out)."""
    text = (build / "build.ninja").read_text()
    objs = re.findall(r"^build (CMakeFiles/" + re.escape(target_dir) + r"/\S+\.obj):", text, re.M)
    return [build / o for o in objs]


def collect(build: Path) -> list[str]:
    game = build_objects(build, "pso_game.dir")
    missing = [o for o in game if not o.exists()]
    if not game or missing:
        sys.exit(f"game objects missing under {build}; build first (cmake --build {build} -t pso_game)")
    psp = [o for o in build_objects(build, "pso.dir") if "/psp/stubs/" not in o.as_posix() and o.exists()]

    undefined = {s for t, s in nm(game, "-u")}
    defined = {s for t, s in nm(game + psp, "--defined-only")}
    defined |= {s for t, s in nm(toolchain_libraries(build), "--defined-only") if t not in ("U", "w", "v")}
    return sorted(undefined - defined - LINKER_PROVIDED)


# ---------------------------------------------------------------------------
# Header lookup


# ---------------------------------------------------------------------------


def header_files() -> list[tuple[Path, Path]]:
    """(include root, header) for every header that can declare a stubbed symbol."""
    out = []
    for root, subdirs, pattern in HEADER_ROOTS:
        for sub in subdirs:
            out += [(root, h) for h in sorted((root / sub).rglob(pattern))]
    return out


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


class Decl:
    def __init__(self, symbol: str, kind: str, text: str, header: Path, root: Path):
        self.symbol, self.kind, self.text, self.header, self.root = symbol, kind, text, header, root


def parse_declaration(symbol: str, text: str) -> tuple[str, str] | None:
    """(kind, declaration without extern) of the first prototype or extern variable of symbol in text."""
    func = re.compile(r"(?:^|[;{}\n])([ \t]*(?!#)[^;{}()#\n=]*?[\w*&\s])\b" + re.escape(symbol) + r"\s*\(", re.M)
    data = re.compile(r"(?:^|[;{}\n])[ \t]*extern\s+([^;{}()#=]*?)\b" + re.escape(symbol) + r"\b\s*((?:\[[^\]]*\])*)\s*;")
    m = data.search(text)
    if m:
        return "data", f"{m.group(1).strip()} {symbol}{m.group(2)}"
    if True:
        for m in func.finditer(text):
            ret = " ".join(m.group(1).split())
            if not ret or ret in ("return", "else") or "inline" in ret or "#define" in ret or "typedef" in ret:
                continue
            # The parameter list, up to its matching parenthesis; a declaration ends in ';'.
            i = m.end()
            depth = 1
            while i < len(text) and depth:
                depth += {"(": 1, ")": -1}.get(text[i], 0)
                i += 1
            rest = text[i:i + 200].lstrip()
            if not re.match(r"(?:__attribute__\s*\(\(.*?\)\)\s*)?(?:AT_ADDRESS\([^)]*\)\s*)?;", rest, re.S):
                continue
            params = " ".join(text[m.end():i - 1].split())
            ret = re.sub(r"^\s*extern\s+(\"C\"\s+)?", "", ret).strip()
            return "func", f"{ret} {symbol}({params})"
    return None


def find_declaration(symbol: str, headers: list[tuple[Path, Path, str]]) -> Decl | None:
    """The first header (or game source) that declares symbol."""
    for root, header, text in headers:
        found = parse_declaration(symbol, text)
        if found:
            return Decl(symbol, found[0], found[1], header, root)
    return None

# Mirrors the compiler settings of CMakeLists.txt (pso_code_settings).


CXX = PSPDEV / "bin" / "psp-g++"


PREPROCESS = [str(CXX), "-E", "-P", "-x", "c++", "-std=gnu++98", "-DPSP", "-D__PSP__", "-D_PSP_FW_VERSION=600",
              f"-I{ROOT / 'psp' / 'include'}", f"-I{GAME_INCLUDE}", f"-I{GAME_SRC}", f"-I{DOLPHIN_INCLUDE}",
              f"-I{PSPDEV / 'psp' / 'include'}", f"-I{PSPDEV / 'psp' / 'sdk' / 'include'}",
              f"-idirafter{GAME_INCLUDE / 'clib'}", "-include", str(ROOT / "psp" / "include" / "psp_compat.h"), "-"]


_preprocessed: dict[tuple[str, ...], str] = {}


def preprocessed(includes: list[str]) -> str:
    """The headers after the preprocessor, as a stub file that includes them sees them."""
    key = tuple(includes)
    if key not in _preprocessed:
        src = "".join(f'#include "{i}"\n' for i in includes)
        res = subprocess.run(PREPROCESS, input=src, capture_output=True, text=True)
        if res.returncode != 0:
            sys.exit(f"preprocessing {includes} failed:\n{res.stderr}")
        _preprocessed[key] = res.stdout
    return _preprocessed[key]


# ---------------------------------------------------------------------------
# Output


# ---------------------------------------------------------------------------


def sdk_library(symbol: str) -> str | None:
    """The Dolphin SDK library a function's name places it in (OSFoo, __OSFoo, GXFoo, ...)."""
    name = symbol.lstrip("_")
    for prefix, lib in SDK_PREFIXES:
        if name.startswith(prefix) and name[len(prefix):][:1].isupper():
            return lib
    return None


def stub_group(decl: Decl) -> tuple[str, list[str]]:
    """(output file under psp/stubs/, headers to include) for a declaration."""
    rel = decl.header.relative_to(decl.root).as_posix()
    # A prototype in a game source has nothing to include: its signature uses only basic types.
    include = [] if decl.root == GAME_SRC else [rel]
    lib = sdk_library(decl.symbol)
    if decl.root == DOLPHIN_INCLUDE and not lib:
        parts = rel.split("/")  # dolphin/gx/GXGeometry.h or dolphin/card.h
        lib = parts[1] if len(parts) > 2 else Path(parts[1]).stem
    if lib:
        # The library's umbrella header declares the types its functions take.
        if (DOLPHIN_INCLUDE / "dolphin" / f"{lib}.h").exists():
            include.append(f"dolphin/{lib}.h")
        return f"dolphin/{lib}.cpp", include
    if rel.startswith("pso/network/"):
        return f"avetcp/{Path(rel).stem}.cpp", include
    return f"game/{Path(rel).stem}.cpp", include


def group_includes(out: str, includes: set[str]) -> list[str]:
    inc = sorted(i for i in includes if i)
    if out.startswith("dolphin/") and "dolphin/os.h" not in inc:
        inc.insert(0, "dolphin/os.h")
    return inc


def stub_body(decl: Decl) -> str:
    if decl.kind == "data":
        return f"{decl.text};\n"
    sig = decl.text
    ret = sig[:sig.index(decl.symbol + "(")].strip()
    if ret.split()[-1] == "void":
        return f"{sig} {{\n    PSP_UNIMPLEMENTED();\n}}\n"
    return (f"{sig} {{\n    PSP_UNIMPLEMENTED();\n"
            f"    {ret} result;\n    memset(&result, 0, sizeof(result));\n    return result;\n}}\n")


HEADER = """\
// Generated by psp/tools/gen_stubs.py; do not edit.
//
// {what}
// Functions the game calls that the PSP port does not implement yet. Each logs
// its name the first time it runs and returns zero. Implement one under
// psp/src/ and run the generator again to drop its stub.

#include <string.h>

#include ""

extern "C" {{

"""


def write(groups: dict[str, list[Decl]], includes: dict[str, set[str]]) -> None:
    for sub in ("dolphin", "avetcp", "game"):
        if (STUBS / sub).exists():
            shutil.rmtree(STUBS / sub)
    for out, decls in sorted(groups.items()):
        path = STUBS / out
        path.parent.mkdir(parents=True, exist_ok=True)
        what = {"dolphin": f"Dolphin SDK: {Path(out).stem} library.",
                "avetcp": "AVE-TCP network stack, to be built on pspnet.",
                "game": "Game code the PSP build leaves out."}[out.split("/")[0]]
        inc = group_includes(out, includes[out])
        text = HEADER.format(what=what, include="")
        text = text.replace('#include ""\n', "".join(f'#include "{i}"\n' for i in inc))
        text += "\n".join(stub_body(d) for d in sorted(decls, key=lambda d: d.symbol))
        text += "\n}\n"
        path.write_text(text)
        print(f"  {path.relative_to(ROOT)}: {len(decls)}")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("build", type=Path, help="the PSP CMake build directory")
    args = ap.parse_args()

    symbols = collect(args.build.resolve())
    headers = [(root, h, strip_comments(h.read_text(errors="replace"))) for root, h in header_files()]

    groups: dict[str, list[Decl]] = defaultdict(list)
    includes: dict[str, set[str]] = defaultdict(set)
    missing = []
    for sym in symbols:
        decl = find_declaration(sym, headers)
        if decl is None:
            missing.append(sym)
            continue
        out, include = stub_group(decl)
        groups[out].append(decl)
        includes[out].update(include)

    # The signature as the compiler sees it: headers pick prototypes under #ifdef.
    for out, decls in groups.items():
        inc = group_includes(out, includes[out])
        if not inc:
            continue
        text = strip_comments(preprocessed(inc))
        for d in decls:
            found = parse_declaration(d.symbol, text)
            if found:
                d.kind, d.text = found

    print(f"{sum(map(len, groups.values()))} stubs:")
    write(groups, includes)
    if missing:
        print(f"\n{len(missing)} symbol(s) with no declaration in the headers; implement them under psp/src/:")
        for sym in missing:
            print(f"  {sym}")
        sys.exit(1)


if __name__ == "__main__":
    main()
