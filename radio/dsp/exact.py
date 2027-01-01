# SPDX-License-Identifier: GPL-3.0-or-later
"""Sixteen adjacent timing hypotheses per CEVA vector for resident L-LTF."""

from __future__ import annotations

import ceva_asm as ca

# The input stops at the end of the largest private join. A final
# partially used group can read at most 79 spare samples from scratch.
TAPS = 0x25000
DOT = 0x6A800
LAG = 0x6AB00
assert 0x68000 + (2048 + 416 + 79) * 4 <= DOT
assert DOT + 176 * 4 <= LAG and LAG + 176 * 4 <= 0x6B000


def _broadcast(asm: ca.CevaAsm) -> None:
    """Expand 64 template entries at r2 into consecutive full vectors."""
    asm.mov_r_r(1, 2)
    asm.mov32_r(TAPS, "r3")
    asm.mov32_r(32, "s1")
    asm.mov32_d(7, 0)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(4)
    asm.bkrep("n3_lts_expand_end")
    asm.pkt(ca.enc_vlddw(1, 0, mode="s1", unit=0, vu=0), ca.enc_vlddw(2, 0, mode="s1", unit=1, vu=1))
    asm.nop(3)
    for half in (0, 1):
        for i in range(0, 8, 2):
            asm.vtransdw(0, 0, 0, 0, i, i + 1, i + 2, half)
    for i in range(1, 9):
        if i == 8:
            asm.label("n3_lts_expand_end")
        asm.vstdw(i, 3, mode="s0")
    asm.nop(3)


def emit_sweep(asm: ca.CevaAsm, decoded: int) -> None:
    """From a10..a9 inclusive compute all LTF and lag-64 dot products.

    The second LTF at s is the first one at s+64. Extend the output
    array by four groups. The extra lag values are never read.
    """
    _broadcast(asm)
    asm.mov32_r(4, "s1")
    asm.mov32_r(DOT, "r3")
    asm.mov32_r(LAG, "r4")
    asm.vmovi(-8, 0)
    asm.vmovi(16, 1)
    asm.vmovi(-16, 2)
    asm.vmovi(8, 3)
    asm.sub(9, 10, 4)
    asm.shift(10, 2, 1, logical=True)
    asm.mov32_d(decoded, 2)
    asm.mov32_d(256, 3)
    asm.mov32_d(0, 8)
    asm.mov32_d(15, 6)
    asm.shift(4, -4, 4, logical=True)
    asm.nop(2)
    asm.add(1, 2, 1)
    asm.nop(2)
    asm.add_imm(4, 5, 4)
    asm.nop(5)
    asm.sub(8, 4, 4)
    asm.nop(5)
    asm.mov_d_to_r(14, 4)
    asm.label("n3_lts_group")
    asm.mov_d_to_r(0, 1)
    asm.add(1, 3, 2)
    asm.mov32_r(TAPS, "r1")
    for r in (12, 13, 14):
        asm.vxor(r, r, r)
    asm.nop(1)
    asm.mov_d_to_r(2, 2)
    asm.mov_lci0(6)
    asm.nop(4)
    asm.bkrep("n3_lts_tap_end")
    # Four taps, each from sixteen starts. A single signed component
    # after >>4 is bounded by |LTF.re|+|LTF.im|, at most 7500.
    for i in range(4):
        asm.pkt(ca.enc_vlddw(0, i, mode="s1", unit=0), ca.enc_vlddw(2, i + 8, mode="s1", unit=1))
    for i in range(4):
        asm.pkt(ca.enc_va_vmpyxp_conj(i, i + 8, i + 8), ca.enc_vlddw(1, 4 + i, mode="s0"))
    for i in range(4):
        asm.vmpyxp_conj(i, i + 4, i)
    asm.vadd16(8, 9, 8)
    asm.vadd16(10, 11, 10)
    asm.vadd16(0, 1, 0)
    asm.nop(1)
    asm.vadd16(2, 3, 2)
    asm.vadd16(8, 10, 8)
    asm.nop(1)
    asm.vadd16(0, 2, 0)
    asm.vadd16(14, 8, 14)
    asm.nop(1)
    asm.vshift(0, 1, 1, logical=True)
    asm.vshift(0, 2, 2)
    asm.nop(2)
    asm.vshift(1, 2, 1)
    asm.vadd32(13, 2, 13)
    asm.nop(2)
    asm.label("n3_lts_tap_end")
    asm.vadd32(12, 1, 12)
    asm.nop(2)
    asm.add_imm(1, 64, 1)
    asm.adds_r(14, 1, 14)
    asm.vshift(13, 0, 2)
    asm.vshiftw(14, 0, 3)
    asm.vshift(12, 3, 1, logical=True)
    asm.tsts_bit(6, 31)
    asm.vshift(2, 1, 2, logical=True)
    asm.vstdw(3, 4, mode="s0")
    asm.vshift(1, 2, 1, logical=True)
    asm.nop(3)
    asm.vadd32(1, 2, 1)
    asm.nop(3)
    asm.vstdw(1, 3, mode="s0")
    asm.br("n3_lts_group", cc="prs0")
    asm.nop(2)
    asm.mov32_r(DOT, "r0")
    asm.mov32_r(DOT + 256, "r1")
    asm.mov32_r(LAG, "r2")


def emit_score(asm: ca.CevaAsm) -> None:
    """a4 = sum of squared scaled components, matching the original loop."""
    asm.pkt(ca.enc_ldw(0, 0, post_inc=True), ca.enc_ldw(1, 1, post_inc=True, unit=1))
    asm.ldw(2, 2, post_inc=True)
    asm.nop(4)
    for i in range(3):
        asm.pkt(
            ca.enc_mpy(i, False, i, False, 4 + i * 2, unit=0), ca.enc_mpy(i, True, i, True, 5 + i * 2, unit=1)
        )
    asm.nop(4)
    asm.pkt(ca.enc_add(4, 5, 4, unit=0), ca.enc_add(6, 7, 6, unit=1))
    asm.add(8, 9, 8)
    asm.nop(4)
    asm.add(4, 6, 4)
    asm.nop(5)
    asm.add(4, 8, 4)
    asm.nop(5)
