# SPDX-License-Identifier: GPL-3.0-or-later
"""Confidence-weighted HT-SIG matching for marginal OP33 candidates.

All 96 transmitted signs are affine functions of 11 length bits and the
not-sounding flag. Fold the signed tone products into a 4096-entry Walsh
spectrum, then perform eight butterfly stages across 256 vectors. The low
four dimensions are already expanded into the 16 lanes by the sign masks.
Out-of-range lengths also compete, but can never select a frame.
"""

from __future__ import annotations

import struct
from collections.abc import Callable

import ceva_asm as ca

from . import window
from .profiles import LEGACY_DATA, MAX_LENGTH, MIN_LENGTH, _header_signs

# Reuse OP31's completed DMA scratch, never its packed output or OP34 state.
PRODUCTS = 0x21800
HARD = PRODUCTS + 512
SUM = HARD + 64
SPECTRUM = 0x22000
assert SUM + 64 <= SPECTRUM and SPECTRUM + 4 * 4096 <= window.ingest.N3_Q3_COMPACT_DMEM

# Appended to the CRC/descrambler section below the existing N3 constants.
DESCRIPTORS = 0x13280
MASKS = DESCRIPTORS + 96 * 12
INDICES = MASKS + 32 * 64
MAX_ERRORS = 23
MIN_POWER = 8192


def build_tables() -> bytes:
    """Two adjacent descriptors must touch distinct vectors in the scatter loop."""

    def pack(length: int, flag: int) -> int:
        return sum(x << (32 * i) for i, x in enumerate(_header_signs(length, flag)))

    base = pack(0, 1)
    basis = [pack(1 << i, 1) ^ base for i in range(11)] + [pack(0, 0) ^ base]
    terms = []
    for symbol in range(2):
        for k in LEGACY_DATA:
            j = 64 * symbol + (k + 32) % 64
            code = sum(((row >> j) & 1) << i for i, row in enumerate(basis))
            mask = (code & 15) | (((base >> j) & 1) << 4)
            terms.append((SPECTRUM + 64 * (code >> 4), PRODUCTS + 4 * j, MASKS + 64 * mask))
    terms.sort()
    assert len(terms) == 96
    blob = bytearray()
    for pair in zip(terms[:48], terms[48:], strict=True):
        assert pair[0][0] != pair[1][0]
        for dst, src, mask in pair:
            blob.extend(struct.pack("<3I", src, mask, dst))
    assert DESCRIPTORS + len(blob) == MASKS
    for mask in range(32):
        blob.extend(struct.pack("<16i", *(-((mask & (16 | i)).bit_count() & 1) for i in range(16))))
    assert DESCRIPTORS + len(blob) == INDICES
    blob.extend(struct.pack("<16I", *range(4096, 4112)))
    assert DESCRIPTORS + len(blob) <= 0x14000
    return bytes(blob)


def _scatter(asm: ca.CevaAsm) -> None:
    """Sum 96 absolute weights in a12 and populate the sparse Walsh spectrum."""
    asm.mov32_r(SPECTRUM, "r0")
    asm.mov32_r(64, "s0")
    asm.mov32_d(31, 0)
    asm.vxor(0, 0, 0)
    asm.mov32_d(0, 12)
    asm.mov32_r(DESCRIPTORS, "r7")
    asm.nop(3)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("n3soft_zero")
    for i in range(8):
        if i == 7:
            asm.label("n3soft_zero")
        asm.vstdw(0, 0, mode="s0")
    asm.nop(2)
    asm.mov32_d(47, 0)
    asm.nop(6)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("n3soft_scatter")
    for i in range(6):
        asm.ldw(7, i, post_inc=True)
    for i in range(6):
        asm.mov_d_to_r(i, i)
    asm.ldw(0, 0, post_inc=False)
    asm.vlddw(1, 1)
    asm.vlddw(2, 2)
    asm.ldw(3, 3, post_inc=False)
    asm.vlddw(4, 4)
    asm.vlddw(5, 5)
    asm.shift(0, -16, 0)
    asm.nop(2)
    asm.shift(3, -16, 3)
    asm.nop(2)
    asm.vmova_a0_vc0()
    asm.abs(0, 1)
    asm.nop(1)
    asm.abs(3, 2)
    asm.vfill(0, 0)
    asm.mov_a_to_a(0, 3)
    asm.nop(2)
    asm.vxor(0, 1, 0)
    asm.add(1, 2, 1)
    asm.nop(1)
    asm.vsub32(0, 1, 0)
    asm.vmova_a0_vc0()
    asm.nop(1)
    asm.vadd32(0, 2, 0)
    asm.add(12, 1, 12)
    asm.vfill(0, 3)
    asm.vstdw(0, 2)
    asm.nop(2)
    asm.vxor(3, 4, 3)
    asm.nop(2)
    asm.vsub32(3, 4, 3)
    asm.nop(2)
    asm.vadd32(3, 5, 3)
    asm.nop(2)
    asm.label("n3soft_scatter")
    asm.vstdw(3, 5)
    asm.nop(4)


def _butterflies(asm: ca.CevaAsm) -> None:
    """Compute all correlations without an absolute-value or polarity shortcut."""
    for stage in range(8):
        step = 1 << stage
        # Small strides can wrap several independent blocks per repeat.
        # For wider strides each group is a separate contiguous repeat.
        asm.mov32_r((step + 1) * 64, "s1")
        for first in range(0, 256, 256 if step <= 4 else 2 * step):
            a = SPECTRUM + 64 * first
            b = a + 64 * step
            asm.mov32_d((32 if step <= 4 else step // 4) - 1, 1)
            for i, ptr in enumerate((a, b, a, b)):
                asm.mov32_r(ptr, f"r{i}")
            asm.nop(2)
            asm.mov_lci0(1)
            asm.nop(3)
            end = f"n3soft_stage_{stage}_{first}"
            asm.bkrep(end)
            modes = ["s1" if (i + 1) % step == 0 else "s0" for i in range(4)]
            for i, mode in enumerate(modes):
                asm.pkt(ca.enc_vlddw(0, i, mode=mode), ca.enc_vlddw(1, i + 4, mode=mode, unit=1))
            for i in range(4):
                asm.vadd32(i, i + 4, i + 8)
            for i in range(4):
                asm.vsub32(i, i + 4, i)
            for i, mode in enumerate(modes):
                asm.vstdw(i + 8, 2, mode=mode)
            for i, mode in enumerate(modes):
                if i == 3:
                    asm.label(end)
                asm.vstdw(i, 3, mode=mode)
            asm.nop(4)


def _select(asm: ca.CevaAsm, sum16: Callable) -> None:
    """Return a6 only for a unique strong result in the allowed length range.

    For each score above 7/8 add 8192. For each above 15/16 also add
    4096 + index. Exactly one strong result and no other plausible result
    gives 12288..16383. The sum for all 4096 hypotheses cannot overflow.
    """
    asm.shift(12, -3, 1)
    asm.shift(12, -4, 2)
    asm.mov32_r(SPECTRUM, "r0")
    asm.mov32_r(INDICES, "r1")
    asm.mov32_r(SUM, "r2")
    asm.mov32_d(63, 4)
    asm.sub(12, 1, 0)
    asm.sub(12, 2, 1)
    asm.vmovi(-31, 1)
    asm.vmovi(13, 2)
    asm.vmovi(16, 3)
    asm.vxor(15, 15, 15)
    asm.vmova_a0_vc0()
    asm.mov_a_to_a(0, 1)
    asm.vlddw(1, 8)
    asm.vfill(3, 14)
    asm.vfill(0, 12)
    asm.nop(2)
    asm.vmova_a0_vc0()
    for i in (8, 9, 10):
        asm.vadd32(i, 14, i + 1)
        asm.nop(2)
    asm.vfill(0, 13)
    asm.vmovi(2, 3)
    asm.mov_lci0(4)
    asm.nop(3)
    asm.vshift(14, 3, 14)
    asm.nop(3)
    asm.bkrep("n3soft_select")
    for i in range(4):
        asm.vlddw(0, i, mode="s0")
    for i in range(4):
        asm.vsub32(12, i, i + 4)
    for i in range(4):
        asm.vsub32(13, i, i)
    for i in range(4):
        asm.vshift(i + 4, 1, i + 4)
    for i in range(4):
        asm.vshift(i, 1, i)
    for i in range(4):
        asm.vshift(i + 4, 2, i + 4)
    for i in range(4):
        asm.vand(i, i + 8, i)
    for i in range(4):
        asm.vsub32(i, i + 4, i)
    for i in range(4):
        asm.vadd32(i + 8, 14, i + 8)
    asm.vadd32(0, 1, 0)
    asm.vadd32(2, 3, 2)
    asm.nop(2)
    asm.vadd32(0, 2, 0)
    asm.nop(2)
    asm.label("n3soft_select")
    asm.vadd32(0, 15, 15)
    asm.nop(4)
    asm.vstdw(15, 2)
    sum16(asm, SUM)
    asm.shift(0, -12, 1)
    asm.mov32_d(2047, 2)
    asm.mov32_d(MIN_LENGTH, 3)
    asm.mov32_d(MAX_LENGTH, 4)
    asm.nop(2)
    asm.sub_imm(1, 3, 1)
    asm.band(2, 0)
    asm.nop(5)
    window._branch_zero(asm, 1, "n3soft_length")
    asm.br("n3soft_reject")
    asm.nop(2)
    asm.label("n3soft_length")
    asm.sub(0, 3, 3)
    asm.sub(4, 0, 4)
    asm.nop(5)
    window._branch_negative(asm, 3, "n3soft_reject")
    window._branch_negative(asm, 4, "n3soft_reject")
    asm.mov_a_to_a(6, 0)
    asm.br("n3soft_done")
    asm.nop(2)
    asm.label("n3soft_reject")
    asm.mov32_d(0, 6)
    asm.label("n3soft_done")
    asm.nop(5)


def emit_match(asm: ca.CevaAsm, sum16: Callable) -> None:
    """Read two relative HT-SIG spectra and return a length or zero in a6."""
    _scatter(asm)
    asm.mov32_d(MIN_POWER, 0)
    asm.nop(5)
    asm.sub(12, 0, 0)
    asm.nop(5)
    window._branch_negative(asm, 0, "n3soft_reject")
    _butterflies(asm)
    _select(asm, sum16)
