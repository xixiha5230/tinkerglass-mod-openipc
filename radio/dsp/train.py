# SPDX-License-Identifier: GPL-3.0-or-later
"""Compute the lag-16 L-STF search in batches on the resident Q3 receiver.

Every 16-sample hop contributes to four overlapping correlations. Sum it
once, then evaluate 16 adjacent starts per vector. Screen with a necessary
bound on the rounded scores. Survivors still get the original exact test.
"""

from __future__ import annotations

import ceva_asm as ca

# The input was already decoded. The OP31 DMA scratch is free up to the
# first cold-start comparison word at 0x21180. Never alias the detail input.
PARTS = 0x20000
CORR = PARTS
ENERGY = 0x20C00
MAX_ROWS = 154  # (2048 samples + 416 from the join) / 16
assert PARTS + ((MAX_ROWS + 3) // 4) * 64 + 64 <= ENERGY
assert ENERGY + (MAX_ROWS + 16) * 4 <= 0x21180


def _hops(asm: ca.CevaAsm, decoded: int) -> None:
    # a11 = rows - 4. Full groups include at most four spare rows in
    # the private decode scratch. They never feed a valid position.
    assert decoded + (MAX_ROWS + 4) * 64 <= 0x6B000
    asm.add_imm(11, 3, 0)
    asm.mov32_r(decoded, "r0")
    asm.mov32_r(decoded + 64, "r1")
    asm.mov32_r(PARTS, "r2")
    asm.mov32_r(128, "s1")
    asm.mov32_r(16, "s2")
    asm.shift(0, -2, 0, logical=True)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("n3_train_hop_end")
    for i in (0, 2):
        asm.pkt(ca.enc_vlddw(0, i, mode="s1", unit=0), ca.enc_vlddw(1, i + 1, mode="s1", unit=1))
    asm.vlddw(0, 4)
    asm.nop(2)
    for i in reversed(range(4)):
        asm.vmpyxp_conj(i, i + 1, i + 4)
    for i in range(4):
        asm.vmpyxp_conj(i, i, i)
    # In each 8-lane VU form [C0..3, E0..3] for each of eight columns.
    for half, r in enumerate((4, 0)):
        for i in range(4):
            asm.vtransdw(r, r + 1, r + 2, r + 3, 2 * i, 8 + 2 * i, 9 + 2 * i, half)
    asm.nop(2)
    for step in (1, 2, 4):
        for i in range(8, 16, 2 * step):
            asm.vadd16(i, i + step, i)
        asm.nop(2)
    asm.label("n3_train_hop_end")
    asm.vstdw(8, 2, mode="s0")
    asm.nop(2)

    # Fold the two VUs together. Only the leading four words per
    # store are live. Each new store replaces the preceding spare lanes.
    for r, off in enumerate((0, 32, 16, 48)):
        asm.mov32_r(PARTS + off, r)
    asm.mov32_r(CORR, "r4")
    asm.mov32_r(ENERGY, "r5")
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("n3_train_fold_end")
    for i in (0, 2):
        asm.pkt(ca.enc_vlddw(i, i, mode="s0", unit=0), ca.enc_vlddw(i + 1, i + 1, mode="s0", unit=1))
    asm.nop(2)
    asm.vadd16(0, 1, 4)
    asm.vadd16(2, 3, 5)
    asm.nop(2)
    asm.vstdw(4, 4, mode="s2")
    asm.label("n3_train_fold_end")
    asm.vstdw(5, 5, mode="s2")
    asm.nop(2)


def _windows(asm: ca.CevaAsm, offset_if: bool) -> None:
    # n = |C|^2 >> 8, d = E1*E2 >> 8, both at most 16384.
    # 3*|C|^2 >= 2*E1*E2 implies 3*n >= 2*d - 2. Evaluate the
    # weaker condition exactly in signed halfwords, then test n != 0.
    # 2*d - 3*n - 3 lies in [-16387,32765] since n <= d.
    # Offset IF also admits 3*Re(C)^2 >= E1*E2. At shift 9 n and d
    # fit in 0..8192. d - 3*n - 3 is negative for every possible hit.
    # n can round to zero here. The scalar check still shifts by eight.
    asm.mov32_d(3, 0)
    asm.sub_imm(11, 1, 1)
    asm.mov32_r(4, "s1")
    asm.mov32_r(60, "s2")
    asm.vlbf(10 if offset_if else 11, "vps0")
    asm.vxor(15, 15, 15)
    asm.vmova_a0_vc0()
    asm.shift(1, -4, 1, logical=True)
    asm.vmovi(-31, 1)
    asm.vfill(0, 14)
    for i in range(4):
        asm.mov32_r(CORR + 4 * i, i)
        asm.mov32_r(ENERGY + 4 * i, i + 4)
    asm.vmovi(16, 0)
    asm.mov_lci0(1)
    asm.nop(3)
    asm.bkrep("n3_train_window_end")
    for i in range(4):
        mode = "s0" if i else "none"
        asm.pkt(
            ca.enc_vlddw(i, i, mode=mode, unit=0),
            ca.enc_vlddw(i + 4, i + 4, mode="s1" if i == 3 else mode, unit=1),
        )
    asm.vlddw(7, 8, mode="s2")
    asm.vadd16(0, 1, 0)
    asm.vadd16(2, 3, 2)
    asm.vadd16(5, 6, 5)
    asm.nop(1)
    asm.vadd16(0, 2, 0)
    asm.vadd16(5, 7, 5)
    asm.nop(2)
    asm.vmpyxp_conj(0, 0, 1)
    asm.vadd16(5, 4, 4)
    asm.vadd16(5, 8, 5)
    asm.nop(2)
    asm.vmpyxp_conj(4, 5, 2)
    asm.vshift(5, 0, 6, logical=True)
    asm.vadd16(1, 1, 3)
    asm.vsub16(15, 1, 7)
    asm.nop(1)
    if not offset_if:
        asm.vadd16(2, 2, 2)
    asm.vadd32(4, 6, 4)
    asm.vadd16(3, 1, 3)
    asm.vsub16(2, 14, 2)
    asm.nop(1)
    asm.vstdw(4, 4, mode="s0")
    asm.vsub16(2, 3, 2)
    asm.nop(2)
    if not offset_if:
        asm.vand(2, 7, 2)
        asm.nop(2)
    asm.vshift(2, 0, 2, logical=True)
    asm.nop(3)
    asm.vshift(2, 1, 2)
    asm.nop(3)
    asm.vand(0, 2, 0)
    asm.nop(3)
    asm.label("n3_train_window_end")
    asm.vstdw(0, 0, mode="s0")
    asm.nop(2)
    asm.vlbf(15, "vps0")
    asm.mov32_r(CORR, "r0")
    asm.mov32_r(ENERGY, "r1")


def emit(asm: ca.CevaAsm, decoded: int, *, offset_if: bool = False) -> None:
    """a11 is the positive position count. Return two chronological streams."""
    _hops(asm, decoded)
    _windows(asm, offset_if)


def emit_candidate(asm: ca.CevaAsm, no_update: str) -> None:
    """Read C and packed powers. Reconstruct the original scalar operands."""
    asm.ldw(0, 0, post_inc=True)
    asm.ldw(1, 1, post_inc=True)
    asm.nop(4)
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br(no_update, cc="pr0")
    asm.nop(2)
    for r, re, im in ((0, 2, 3), (1, 9, 8)):
        asm.pkt(ca.enc_mpy(r, False, 13, False, re, unit=0), ca.enc_mpy(r, True, 13, False, im, unit=1))
    asm.nop(5)
