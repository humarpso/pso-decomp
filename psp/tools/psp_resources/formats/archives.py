"""Archives and compressed files: every entry converted that the converters
know (entries.py); the archives' own tables in the byte order the game reads
on the PSP (containers.py)."""

from __future__ import annotations

import struct

from ..core import Converted, Native, Pending, converter
from . import ginja, ninja, skin, texture
from .containers import rebuild_afs, rebuild_bml, rebuild_gsl
from .entries import NotConverted, convert_compressed, convert_entry, convert_plain


@converter("bml", ["*.bml"], version=20)
def bml_file(rel: str, data: bytes):
    """BML archives: little-endian table; models, motions and textures converted."""
    try:
        # Ginja models with long triangles (floors such as the Dragon arena's)
        # get cuttable blocks too, as scenes do: the GE drops those triangles
        # near the camera on a real PSP (dolphin/gx_cut.c).
        with texture.halving_for(rel), skin.unweighted_for(rel), ginja.scene_blocks(True):
            def entry(name: str, body: bytes):
                skin.set_entry(name)
                return convert_entry(name, body)
            return Converted(rebuild_bml(data, entry, entry))
    except (ValueError, struct.error) as e:
        return Pending(str(e))


@converter("gsl", ["*.gsl"], version=19)
def gsl_file(rel: str, data: bytes):
    """GSL archives: little-endian table, the entries converted."""
    with texture.halving_for(rel):
        return Converted(rebuild_gsl(data, convert_entry))


@converter("afs", ["ItemTexture.afs", "ItemKT.afs", "ItemModel.afs", "pl*tex.afs", "plZsmpnj.afs"], version=14)
def afs_file(rel: str, data: bytes):
    """AFS archives of textures and models (bare or PRS-compressed)."""
    converted = rebuild_afs(data, convert_entry)
    return Converted(converted) if converted is not None else Native()


# PRS files with nothing to convert: symbolchatcolli.prs is little-endian
# already (TOSymbolchatColli.cpp swaps it with bswap_32, a no-op on the PSP);
# switcher.prs is a PowerPC DOL the game never loads (it reads switcher.dol).
PRS_NATIVE = ("symbolchatcolli.prs", "switcher.prs")


@converter("prs", ["*.prs"], version=15)
def prs_file(rel: str, data: bytes):
    """PRS-compressed files: what entries.py knows converted, others pending."""
    if rel.replace("\\", "/").split("/")[-1].lower() in PRS_NATIVE:
        return Native()
    try:
        converted = convert_compressed(rel, data)
    except NotConverted as e:
        return Pending(str(e))
    if converted is None:
        return Pending("PRS-compressed file of a kind not converted yet")
    return Converted(converted)


@converter("ninja", ["*.nj", "*.njm", "*.gj"], version=16)
def ninja_file(rel: str, data: bytes):
    """Ninja chunk files: models, motions and texture lists."""
    if not ninja.is_chunk_file(data):
        return Pending("not a Ninja chunk file")
    try:
        return Converted(convert_plain(rel, data))
    except NotConverted as e:
        return Pending(str(e))
