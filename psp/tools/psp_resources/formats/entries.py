"""What any archive entry (or file) holds, converted for the PSP: textures,
Ninja chunk files (models, motions, texture lists) and archives of them, bare
or PRS-compressed. Used by the archive converters (archives.py) for every
entry, and by them for the files themselves."""

from __future__ import annotations

import fnmatch
import struct

from .. import prs
from . import ninja, rel, texture
from .containers import rebuild_afs, rebuild_bml, rebuild_gsl


class NotConverted(Exception):
    """Data this converter knows but cannot convert yet (the reason)."""


def convert_plain(name: str, data: bytes) -> bytes | None:
    """Uncompressed data for the PSP, or None if it is nothing known.
    Raises NotConverted for known data that cannot be converted yet."""
    converted = texture.convert_texture_data(data)
    if converted is not None:
        return converted
    if ninja.is_chunk_file(data):
        converted, skipped = ninja.convert_chunk_file(data)
        if skipped:
            raise NotConverted("Ninja chunks not converted yet: " + ", ".join(sorted(set(skipped))))
        return converted
    base = name.replace("\\", "/").split("/")[-1].lower()
    if base.endswith(".cpt") or base == "chatsensor.prs" or fnmatch.fnmatch(base, "ws_data_*.bin"):  # encrypted RELs
        from .encrypted import _convert_encrypted_rel
        try:
            return _convert_encrypted_rel(name, data)
        except (ValueError, struct.error) as e:
            raise NotConverted(f"encrypted REL: {e}")
    if rel.family(name) is not None:
        try:
            stats: dict = {}
            converted = rel.convert_rel(name, data, stats)
        except (ValueError, struct.error) as e:
            raise NotConverted(f"REL: {e}")
        if stats.get("uncovered"):
            raise NotConverted(f"REL walker leaves bytes unexplained in {name}")
        return converted
    if data[:4] == b"AFS\0":
        return rebuild_afs(data, convert_entry)
    if name.lower().endswith(".bml"):
        from . import skin

        def entry(entry_name: str, body: bytes):
            skin.set_entry(entry_name)  # for skin.UNWEIGHTED_FILES
            return convert_entry(entry_name, body)

        from . import ginja

        try:
            with skin.unweighted_for(name), ginja.scene_blocks(True):  # as archives.bml_file
                return rebuild_bml(data, entry, entry)
        except (ValueError, struct.error):
            return None
    if name.lower().endswith(".gsl"):
        return rebuild_gsl(data, convert_entry)
    return None


def convert_compressed(name: str, data: bytes) -> bytes | None:
    """PRS-compressed data for the PSP, recompressed; None if it is nothing known."""
    try:
        plain = prs.decompress(data, max_output_size=16 << 20)
    except Exception:
        return None
    converted = convert_plain(name, plain)
    return None if converted is None else prs.compress(converted)


def convert_entry(name: str, data: bytes) -> bytes | None:
    """An archive entry for the PSP, or None to keep it as it is (nothing
    known, or known but not convertible yet)."""
    try:
        converted = convert_plain(name, data)
        if converted is not None:
            return converted
        return convert_compressed(name, data)
    except NotConverted:
        return None
