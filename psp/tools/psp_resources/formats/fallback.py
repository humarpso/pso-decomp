"""Everything without a converter yet: shipped as it is and listed in the
report as pending, grouped by extension."""

from pathlib import PurePosixPath

from ..core import Pending, converter


@converter("unconverted", ["*"])
def unconverted(rel: str, data: bytes):
    ext = PurePosixPath(rel).suffix.lower() or "(none)"
    return Pending(f"no converter for {ext} files")
