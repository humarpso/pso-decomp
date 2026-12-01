#!/usr/bin/env python3
"""Converts the GameCube disc's files into the PSP's UMD contents.

Each file is rewritten into what the game code reads natively on the PSP:
little-endian where the GameCube read big-endian, textures in PSP GE pixel
formats, models and motions in layouts the GE draws directly, music in a
format the PSP decodes. The converters live in psp/tools/psp_resources/formats/;
files without one yet are copied as they are and listed as pending in the
report (psp_resources_report.json, next to the cache).

Usage:
  python3 psp/tools/psp_resources.py DISC_FILES USRDIR --cache build/psp/psp_resources.json
"""

import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from psp_resources.core import run  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src", type=Path, help="the GameCube disc's files/ directory")
    ap.add_argument("dst", type=Path, help="the UMD's PSP_GAME/USRDIR")
    ap.add_argument("--cache", type=Path, required=True, help="conversion cache (JSON); the report goes next to it")
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 1, help="parallel conversions")
    ap.add_argument("-v", "--verbose", action="store_true", help="list every file processed")
    args = ap.parse_args()
    return run(args.src.resolve(), args.dst.resolve(), args.cache.resolve(), args.jobs, args.verbose)


if __name__ == "__main__":
    sys.exit(main())
