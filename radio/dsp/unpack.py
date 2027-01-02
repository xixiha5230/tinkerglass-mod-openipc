# SPDX-License-Identifier: GPL-3.0-or-later
"""Normalize compact and skewed DMA layouts before splitting RF lanes.

The producer and the claim always count physical 24 KiB spans. With skewed
path timing, RXDFE updates just one of the two words at each 8-byte strobe.
The second strobe of each 16-byte pair carries both up-to-date values.
Each word contains two IQ8 pairs for HT20 or one IQ16 pair for HT40.
"""

from __future__ import annotations

import ceva_asm as ca

from . import cursor, rate
from . import resident as rx

PROBES = 24
DOUBLE, HALF, CHECKS = range(cursor.BASE + 0x60, cursor.BASE + 0x6C, 4)
assert CHECKS < min(cursor.GUARDS)
# OP34 can keep running in between the two DDMA completions. Its amplitude
# reductions only use the first 192 bytes of TRANS. OP32/33 cannot run
# until we have assembled a complete block. The join suffix is untouched.
SAVE = rate.TRANS + 0x1000
SIZE = rx.TILE // 2
assert SAVE + SIZE == rx.window.JOIN_DMEM
assert SIZE == 12288 and rx.TILES == 23
EXTRA = rx.TILE - rate.OUTPUT * 8


def detect(a: ca.CevaAsm) -> None:
    """Confirm a repeated half-lane in either direction on a completed DDMA."""
    rx._load(a, DOUBLE, 4)
    rx._zero(a, 4, "pair_probe")
    rx._go(a, "pair_fold")
    a.label("pair_probe")
    rx._load(a, CHECKS, 4)
    a.sub_imm(4, PROBES, 4)
    a.nop(5)
    rx._negative(a, 4, "pair_detect")
    rx._go(a, "pair_ready")
    a.label("pair_detect")
    # Spread 16 probes through the middle of a block. Count patterns
    # [A-,B,A,B,A,B+] and [A,B-,A,B,A+,B]. Reject constant triplets,
    # including all-zero warm-up. Either individual lane may be silent.
    a.mov32_r(rate.RAW + 4096, 0)
    a.mov32_r(rate.RAW + 4104, 1)
    a.mov32_r(rate.RAW + 4112, 3)
    a.mov32_r(1024, "s0")
    a.mov32_d(0, 6)
    a.mov32_d(16, 8)
    a.mov32_d(0, 9)
    a.mov32_d(0, 10)
    a.nop(5)
    a.label("pair_item")
    a.pkt(ca.enc_ld2dw(0, 0, mode="s0"), ca.enc_ld2dw(1, 2, mode="s0", unit=1))
    a.ld2dw(3, 4, mode="s0")
    a.nop(5)
    a.sub(0, 2, 0)
    a.sub(1, 3, 1)
    a.sub(4, 2, 4)
    a.sub(5, 3, 5)
    a.nop(5)
    a.bor(5, 0)
    a.bor(4, 1)
    a.nop(5)
    a.bor(0, 6)
    a.nop(5)
    a.bor(1, 6)
    rx._zero(a, 0, "pair_odd")
    rx._zero(a, 1, "pair_even")
    rx._go(a, "pair_next")
    a.label("pair_odd")
    rx._zero(a, 1, "pair_next")
    a.add_imm(9, 1, 9)
    rx._go(a, "pair_next")
    a.label("pair_even")
    a.add_imm(10, 1, 10)
    a.label("pair_next")
    a.sub_imm(8, 1, 8)
    a.nop(5)
    rx._zero(a, 8, "pair_decide")
    rx._go(a, "pair_item")
    a.label("pair_decide")
    a.mov32_d(11, 11)
    a.nop(5)
    a.sub(11, 9, 9)
    a.sub(11, 10, 10)
    a.nop(5)
    rx._negative(a, 9, "pair_latch")
    rx._negative(a, 10, "pair_latch")
    # Only informative compact observations consume the probe budget.
    # A double-stride lock always leaves CHECKS < PROBES.
    rx._zero(a, 6, "pair_ready")
    rx._increment(a, CHECKS)
    rx._go(a, "pair_ready")
    a.label("pair_latch")
    rx._set(a, DOUBLE, 1)
    rx._set(a, rx.MODE, rate.GAP)


def _fold(a: ca.CevaAsm) -> None:
    # VU0 takes raw records 0,8,2,10 and VU1 takes 4,12,6,14. The first
    # transpose extracts the complete pairs, the second restores time order.
    a.mov32_r(rate.RAW, 0)
    a.mov32_r(rate.RAW + 64, 1)
    for i, stride in enumerate((128, -96, 96, 64)):
        a.mov32_r(stride, "s" + str(i))

    def load(i: int) -> None:
        mode = ("s0", "s1", "s0", "s2")[i]
        a.pkt(
            ca.enc_vlddw(0, 4 + i, mode=mode, unit=0, vu=0), ca.enc_vlddw(1, 4 + i, mode=mode, unit=1, vu=1)
        )

    # On 4R overlap the next loads with the second transpose. The final
    # group must drain without looking past the current DDMA.
    a.mov32_d(rx.TILE // 256 - 1, 6)
    a.nop(6)
    a.mov_lci0(6)
    a.nop(3)
    a.bkrep("pair_fold_end")
    for i in range(4):
        load(i)
    a.nop(2)
    for drain in range(1):
        a.vtransdw(4, 5, 6, 7, 2, 0, 1, 0)
        a.vtransdw(4, 5, 6, 7, 6, 2, 3, 0)
        a.nop(2)
        a.vtransdw(0, 1, 2, 3, 0, 8, 9, 0)
        a.vtransdw(0, 1, 2, 3, 2, 8, 9, 1)
        a.nop(2)
        a.vstdw(8, 3, mode="s3")
        if not drain:
            a.label("pair_fold_end")
        a.vstdw(9, 3, mode="s3")
    a.nop(3)


def _join(a: ca.CevaAsm) -> None:
    # The second half was compacted in place in RAW. Move it up by
    # 12 KiB while restoring the first half, without changing the halo.
    a.mov32_r(rate.RAW, 0)
    a.mov32_r(SAVE, 1)
    a.mov32_r(rate.RAW + SIZE, 2)
    a.mov32_r(rate.RAW, 3)
    width = 4
    a.mov32_d(SIZE // (32 * width) - 1, 6)
    a.nop(6)
    a.mov_lci0(6)
    a.nop(3)
    a.bkrep("pair_join_end")
    if width == 8:
        for i in range(0, width, 2):
            a.pkt(ca.enc_vlddw(0, i, mode="s3"), ca.enc_vlddw(1, i + 1, mode="s3", unit=1))
    else:
        for i in range(4):
            a.vlddw(i % 2, i, mode="s3")
    for i in range(width):
        if i == width - 1:
            a.label("pair_join_end")
        a.vstdw(i, 2 + i % 2, mode="s3")
    a.nop(3)


def normalize(a: ca.CevaAsm) -> None:
    """Consume exactly one existing credit per DDMA, including at ring wrap."""
    a.label("pair_begin")
    detect(a)
    a.label("pair_fold")
    rx._load(a, HALF, 7)
    rx._zero(a, 7, "pair_first")
    a.mov32_r(rate.RAW, 3)
    rx._go(a, "pair_compact")
    a.label("pair_first")
    a.mov32_r(SAVE, 3)
    a.label("pair_compact")
    _fold(a)
    rx._zero(a, 7, "pair_wait")
    rx._set(a, HALF, 0)
    _join(a)
    rx._go(a, "pair_ready")
    a.label("pair_wait")
    rx._set(a, HALF, 1)
    rx._go(a, "rx_half_advance")
    a.label("pair_ready")


def extra(a: ca.CevaAsm) -> None:
    """OP33 sees every second physical address when two spans make a block."""
    a.label("pair_step")
    dest = rx.ingest.N3_Q3_EXTRA_BYTES
    rx._load(a, DOUBLE, 4)
    rx._zero(a, 4, "pair_single_step")
    rx._load(a, rx.SOURCE, 4)
    a.mov32_d(rx.ingest.RING.end - rx.TILE, 5)
    a.nop(5)
    a.sub(4, 5, 4)
    a.nop(5)
    rx._zero(a, 4, "pair_last_step")
    rx._set(a, dest, EXTRA + rx.TILE)
    rx._go(a, "pair_stepped")
    a.label("pair_last_step")
    rx._set(a, dest, EXTRA + rx.TILE - rx.ingest.RING.length)
    rx._go(a, "pair_stepped")
    a.label("pair_single_step")
    rx._set(a, dest, EXTRA)
    a.label("pair_stepped")
