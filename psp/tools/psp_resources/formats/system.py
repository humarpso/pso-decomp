"""Files the PSP build does not convert on purpose."""

from ..core import Dropped, Skipped, converter


@converter("executable", ["*.dol"])
def executable(rel: str, data: bytes):
    """GameCube executables: the PSP has its own."""
    return Dropped("GameCube executable")


@converter("video", ["*.sfd"])
def video(rel: str, data: bytes):
    """Sofdec videos: not converted for now."""
    return Skipped("video, not converted for now")
