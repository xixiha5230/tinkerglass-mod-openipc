# SPDX-License-Identifier: GPL-3.0-or-later
"""ANT2 + ANT3 diversity for the continuous 30.72 MHz OP35 receiver.

A single DMA word pair holds simultaneous observations. Estimate a flat
phase on decimated pairs, then rotate and add during the existing transpose.
Hold the weights throughout a captured window, including its HT header.
"""

from __future__ import annotations

import struct

import ceva_asm as ca

from . import cursor, direct, rate
from . import resident as rx

# OP35 direct mode owns the observer page. Do not touch the guarded
# four-byte producer transfer or the 32-entry CP history.
COMBINED, ANT2, ANT3, HELD = range(cursor.BASE + 0x50, cursor.BASE + 0x60, 4)
WEIGHTS = cursor.BASE + 0xC0
assert COMBINED == direct.COMPACT_TAG + 4 and HELD < min(cursor.GUARDS)
assert max(cursor.GUARDS) < WEIGHTS and WEIGHTS + 64 == cursor.BASE + cursor.SIZE
ONE = 1 << 14
HALF = ONE // 2
DIAGONAL = 5793  # round(8192 / sqrt(2))
PAIRS = 64
STRIDE = rate.INPUT // PAIRS
assert STRIDE * PAIRS == rate.INPUT


def initial_state() -> bytes:
    """Exercise the sum (A + j*B)/2 before the first producer read."""
    return bytes(WEIGHTS - cursor.BASE) + struct.pack("<4h", HALF, 0, 0, HALF) * 8


def _estimate(a: ca.CevaAsm) -> None:
    # Load from the centre of each stratum. Treat both signed halfwords as
    # high halves after >>4. Even 64 full-scale complex pairs fit in int32.
    a.mov32_r(rate.RAW + STRIDE * 4, 0)
    a.mov32_r(STRIDE * 8, "s0")
    a.mov32_d(PAIRS - 1, 4)
    for reg in range(8, 16):
        a.mov32_d(0, reg)
    a.mov_lci0(4)
    a.nop(3)
    a.bkrep("div_sum_end")
    a.ld2dw(0, 0, mode="s0")
    a.nop(5)
    for src, dst in ((0, 2), (1, 4)):
        a.shift(src, 16, dst)
        a.shift(src, -4, dst + 1)
    a.nop(4)
    a.shift(2, -4, 2)
    a.shift(4, -4, 4)
    a.nop(5)
    for i, (x, y, u, v) in enumerate(((2, 2, 4, 4), (3, 3, 5, 5), (2, 4, 3, 5), (3, 4, 2, 5))):
        if i == 3:
            a.label("div_sum_end")
        a.pkt(ca.enc_mac(x, True, y, True, 8 + 2 * i), ca.enc_mac(u, True, v, True, 9 + 2 * i, unit=1))
    a.nop(5)
    a.add(8, 10, 2)  # E2
    a.add(9, 11, 3)  # E3
    a.add(12, 13, 4)  # Re(ANT2 * conj(ANT3))
    a.sub(14, 15, 5)  # Im(ANT2 * conj(ANT3))
    a.nop(5)
    a.add(2, 3, 6)
    a.sub(2, 3, 7)
    a.abs(4, 8)
    a.abs(5, 9)
    a.nop(3)
    a.shift(6, -2, 6)
    a.nop(2)
    a.sub(8, 9, 10)
    a.nop(5)


def _sector(a: ca.CevaAsm, *, vertical: bool) -> None:
    # Let M, m be the larger and smaller absolute components. The
    # projection bound for a usable sum is M + m/2 > (E2 + E3)/4.
    # Use the nearest octant, approximating tan(pi/8) by 3/8.
    major, minor = (9, 8) if vertical else (8, 9)
    a.shift(minor, -1, 11)
    a.shift(major, -1, 12)
    a.shift(major, -3, 13)
    a.nop(4)
    a.add(major, 11, 11)
    a.sub(12, 13, 12)
    a.nop(5)
    a.sub(6, 11, 11)
    a.sub(12, minor, 12)
    a.nop(5)
    ok = "div_y_ok" if vertical else "div_x_ok"
    a.label(ok)
    rx._negative(a, 12, "div_diagonal")
    rx._negative(a, 5 if vertical else 4, "div_down" if vertical else "div_left")
    rx._go(a, "div_up" if vertical else "div_right")


def select(a: ca.CevaAsm) -> None:
    """Run only on a validated tile after DDMA completion, before gathering."""
    a.label("div_begin")
    if getattr(a, "q3_wide", False):
        from . import ht40

        ht40.hold_projection(a)
    rx._load(a, rx.MODE, 4)
    a.sub_imm(4, rate.GAP, 4)
    a.nop(5)
    rx._zero(a, 4, "div_estimate")
    rx._load(a, rx.WIN_STATE + rx.window.ST_ACTIVE, 4)
    rx._zero(a, 4, "div_estimate")
    rx._increment(a, HELD)
    rx._go(a, "div_end")
    a.label("div_estimate")
    _estimate(a)
    _decision(a)
    a.mov32_r(WEIGHTS, 0)
    a.nop(3)
    for _ in range(8):
        a.st2dw(0, 0)
    a.nop(3)
    a.label("div_end")


def _decision(a: ca.CevaAsm) -> None:
    """Output Q14 ANT2 and ANT3 weights in a0/a1 for either capture format."""
    rx._negative(a, 10, "div_vertical")
    _sector(a, vertical=False)
    a.label("div_vertical")
    _sector(a, vertical=True)
    a.label("div_diagonal")
    rx._negative(a, 4, "div_left_half")
    rx._negative(a, 5, "div_se")
    rx._go(a, "div_ne")
    a.label("div_left_half")
    rx._negative(a, 5, "div_sw")
    rx._go(a, "div_nw")
    for label, x, y in (
        ("right", HALF, 0),
        ("left", -HALF, 0),
        ("up", 0, HALF),
        ("down", 0, -HALF),
        ("ne", DIAGONAL, DIAGONAL),
        ("se", DIAGONAL, -DIAGONAL),
        ("nw", -DIAGONAL, DIAGONAL),
        ("sw", -DIAGONAL, -DIAGONAL),
    ):
        a.label("div_" + label)
        a.mov32_d((x & 0xFFFF) | ((y & 0xFFFF) << 16), 1)
        rx._go(a, "div_mix")
    a.label("div_mix")
    a.mov32_d(HALF, 0)
    rx._increment(a, COMBINED)
    rx._go(a, "div_publish")
    a.label("div_select_one")
    rx._negative(a, 7, "div_ant3")
    a.label("div_ant2")
    a.mov32_d(ONE, 0)
    a.mov32_d(0, 1)
    rx._increment(a, ANT2)
    rx._go(a, "div_publish")
    a.label("div_ant3")
    a.mov32_d(0, 0)
    a.mov32_d(ONE, 1)
    rx._increment(a, ANT3)
    a.label("div_publish")
