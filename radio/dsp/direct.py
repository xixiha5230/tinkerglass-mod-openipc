# SPDX-License-Identifier: GPL-3.0-or-later
"""OP35 local producer. M7 supplies time, ACK and STOP, never a cursor or count."""

from __future__ import annotations

import ceva_asm as ca

from . import resident as rx
from .cursor import BASE, CANARY, LENGTH, POINTER, WORD
from .ingest import RING
from .resident import _copy, _go, _increment, _load, _negative, _set, _store, _zero

# Nine counters for the terminal AP summary, followed by the last validated
# cursor for CP telemetry. No external input is mapped to this DMEM section.
MAGIC, READS, VALID, INVALID, WRAPS, EPOCH, LATE, MAX_UNREAD, PEAK = range(BASE, BASE + 36, 4)
LAST, LOCAL, AVAILABLE, CLOCK, SPAN, MOVED, PARKED, INTERVAL = range(BASE + 36, BASE + 68, 4)
FALLBACK, KEPT, COMPACT_TAG = range(BASE + 68, BASE + 80, 4)
PROFILE = 0x33525043
# A zero-filled application buffer after the firmware terminator. No
# executable section or DSP destination references this MPDU history.
HISTORY_OFFSET = 0x35000
HISTORY_SLOTS = 32
HISTORY_BYTES = HISTORY_SLOTS * 0x500
assert HISTORY_OFFSET + HISTORY_BYTES <= 0x40000
TILE_CYCLES = 62_400  # 100 us at the stock rate, on the M7 DWT clock
HALF_CYCLES = rx.TILES * TILE_CYCLES // 2
MIN_INTERVAL = TILE_CYCLES // 5
DISARMED_INTERVAL = 2 * TILE_CYCLES
assert rx.TILE * rx.TILES == LENGTH and rx.TILES == 23 and rx.TILE == 0x6000
assert COMPACT_TAG + 4 < WORD - 4 and DISARMED_INTERVAL < HALF_CYCLES


def init(a: ca.CevaAsm) -> None:
    _set(a, MAGIC, PROFILE)
    _set(a, WORD - 4, CANARY)
    _set(a, WORD + 4, CANARY)


def _read(a: ca.CevaAsm) -> None:
    # The engine is idle on entry to rx_schedule. No samples are released
    # until the bounded 4-byte read and both destination guards have passed.
    _increment(a, READS)
    _set(a, WORD, CANARY)
    a.mov32_d(POINTER, 0)
    a.mov32_d(WORD, 1)
    a.mov32_d(4, 2)
    a.nop(5)
    a.label("direct_issue")
    a.call_label("sub_ddma_in")
    a.nop(2)
    a.call_label("sub_ddma_in_poll")
    a.nop(2)
    _zero(a, 3, "rx_no_dma")
    a.mov32_d(rx.MAX_DMA_POLLS, 4)
    a.nop(5)
    a.sub(4, 3, 4)
    _load(a, PEAK, 5)
    a.sub(5, 4, 5)
    a.nop(5)
    _negative(a, 5, "direct_longer")
    _go(a, "direct_check")
    a.label("direct_longer")
    _store(a, PEAK, 4)
    a.label("direct_check")
    for addr in (WORD - 4, WORD + 4):
        rx._check(a, addr, CANARY)
    _load(a, WORD, 9)
    a.mov32_d(7, 10)
    a.mov32_d(RING.base, 11)
    a.mov32_d(RING.end, 12)
    a.nop(5)
    a.band(9, 10)
    a.sub(9, 11, 11)
    a.sub(12, 9, 12)
    a.nop(5)
    rx._require_zero(a, 10, "direct_invalid")
    _negative(a, 11, "direct_invalid")
    _negative(a, 12, "direct_invalid")
    _zero(a, 12, "direct_end")
    _go(a, "direct_valid")
    a.label("direct_end")
    a.mov32_d(RING.base, 9)  # exact one-past-end is an alias of the first slot
    a.nop(5)
    a.label("direct_valid")
    _increment(a, VALID)


def _half_limit(a: ca.CevaAsm, dest: int, tmp: int) -> None:
    """A ring revolution takes half the time with staggered RXDFE updates."""
    half_cycles = RING.tiles * TILE_CYCLES // 2
    a.mov32_d(half_cycles - 1, dest)
    from . import unpack

    normal = f"direct_normal_half_{dest}"
    # Use the faster producer's ceiling even before format detection.
    # Only PROBES informative compact tiles can lift that restriction.
    _load(a, unpack.CHECKS, tmp)
    a.sub_imm(tmp, unpack.PROBES, tmp)
    a.nop(5)
    _zero(a, tmp, normal)
    a.mov32_d(half_cycles // 2 - 1, dest)
    a.label(normal)


def _advance(a: ca.CevaAsm) -> None:
    # a9 is normalized. Convert the signed byte debt and producer movement
    # to complete tiles without rounding a partially written sample up.
    _load(a, LAST, 10)
    _store(a, LAST, 9)
    _load(a, LOCAL, 11)
    _zero(a, 11, "direct_anchor")
    _load(a, SPAN, 12)
    _half_limit(a, 13, 14)
    a.nop(5)
    a.sub(13, 12, 13)
    a.nop(5)
    _negative(a, 12, "direct_late")
    _negative(a, 13, "direct_late")
    a.sub(9, 10, 10)
    a.nop(5)
    _zero(a, 10, "direct_static")
    _negative(a, 10, "direct_wrap")
    _go(a, "direct_delta")
    a.label("direct_wrap")
    a.mov32_d(RING.length, 12)
    a.nop(5)
    a.add(10, 12, 10)
    _increment(a, WRAPS)
    a.label("direct_delta")
    _load(a, PARKED, 4)
    rx._require_zero(a, 4, "direct_anchor")
    _copy(a, CLOCK, MOVED)
    a.mov32_d(RING.length // 2 - 1, 13)
    _load(a, AVAILABLE, 12)
    a.sub(13, 10, 14)
    a.add(12, 10, 12)
    a.nop(5)
    _negative(a, 14, "direct_late")
    # unread = (local - claim) * 24576 + available
    _load(a, rx.CLAIM, 6)
    a.sub(11, 6, 6)
    a.nop(5)
    _negative(a, 6, "rx_bad_grant")
    a.shift(6, 13, 7)
    a.shift(6, 14, 8)
    a.nop(5)
    a.add(7, 8, 7)
    a.nop(5)
    a.add(7, 12, 7)
    a.nop(5)
    a.sub(13, 7, 13)
    a.nop(5)
    _negative(a, 13, "direct_late")
    _load(a, MAX_UNREAD, 6)
    a.sub(6, 7, 6)
    a.nop(5)
    _negative(a, 6, "direct_peak")
    _go(a, "direct_count")
    a.label("direct_peak")
    _store(a, MAX_UNREAD, 7)
    a.label("direct_count")
    a.mov32_d(rx.TILE, 8)
    a.nop(5)
    # Bounds above imply at most eleven subtractions.
    a.label("direct_one")
    a.sub(12, 8, 7)
    a.nop(5)
    _negative(a, 7, "direct_save")
    a.add_imm(11, 1, 11)
    a.sub(12, 8, 12)
    a.nop(5)
    _go(a, "direct_one")
    a.label("direct_save")
    _store(a, AVAILABLE, 12)
    _store(a, LOCAL, 11)
    _go(a, "direct_pace")


def _anchor(a: ca.CevaAsm, bits: int) -> None:
    # ceil(offset / TILE) modulo the tile count. The skipped prefix is signed debt,
    # including when the next aligned sample is in the next revolution.
    a.label("direct_late")
    _increment(a, LATE)
    a.label("direct_anchor")
    _set(a, PARKED, 0)
    _copy(a, CLOCK, MOVED)
    _increment(a, EPOCH)
    # An anchor already discards old credits. On epoch wrap invalidate
    # the previous claim before presenting the new first tile.
    a.mov32_d(128, 5)
    a.nop(5)
    a.sub(4, 5, 5)
    a.nop(5)
    _negative(a, 5, "direct_epoch_ok")
    _set(a, rx.CLAIM, 0)
    _set(a, EPOCH, 1)
    _load(a, EPOCH, 4)
    a.label("direct_epoch_ok")
    a.mov32_d((1 << (31 - bits - rx.ORIGIN_BITS)) - 1, 5)
    a.mov32_d(RING.base, 6)
    a.mov32_d(rx.TILE, 7)
    a.mov32_d(0, 8)
    a.nop(5)
    a.sub(5, 4, 5)
    a.sub(9, 6, 9)
    a.nop(5)
    _negative(a, 5, "rx_bad_grant")
    a.label("direct_align")
    _zero(a, 9, "direct_aligned")
    _negative(a, 9, "direct_aligned")
    a.sub(9, 7, 9)
    a.add_imm(8, 1, 8)
    a.nop(5)
    _go(a, "direct_align")
    a.label("direct_aligned")
    _store(a, AVAILABLE, 9)
    a.sub_imm(8, RING.tiles, 5)
    a.shift(4, bits + rx.ORIGIN_BITS, 4, logical=True)
    a.nop(5)
    _zero(a, 5, "direct_origin_zero")
    a.shift(8, bits, 8, logical=True)
    a.nop(5)
    a.bor(8, 4)
    a.nop(5)
    a.label("direct_origin_zero")
    _store(a, LOCAL, 4)
    _go(a, "direct_pace")


def sample(a: ca.CevaAsm, bits: int = rx.COUNT_BITS) -> None:
    """Predict the next useful observation. Only the cursor can grant data."""
    _load(a, rx.PULSE, 4)
    _load(a, CLOCK, 5)
    a.sub(4, 5, 6)
    _load(a, INTERVAL, 7)
    _negative(a, 6, "direct_refresh")
    a.sub(6, 7, 7)
    a.nop(5)
    _negative(a, 7, "direct_exit")
    a.label("direct_refresh")
    _store(a, CLOCK, 4)
    _store(a, SPAN, 6)
    _read(a)
    _advance(a)
    _anchor(a, bits)
    a.label("direct_static")
    # Never use the jump from an old idle cursor as newly written IQ.
    _load(a, CLOCK, 4)
    _load(a, MOVED, 5)
    a.mov32_d(2 * TILE_CYCLES, 6)
    a.nop(5)
    a.sub(4, 5, 4)
    a.nop(5)
    a.sub(4, 6, 4)
    a.nop(5)
    _negative(a, 4, "direct_exit")
    _set(a, PARKED, 1)
    _go(a, "direct_exit")
    a.label("direct_invalid")
    _increment(a, INVALID)
    _set(a, LOCAL, 0)
    _set(a, INTERVAL, DISARMED_INTERVAL)
    _go(a, "direct_exit")
    a.label("direct_pace")
    # Short runs wake early at two ticks per remaining byte. Both paths
    # clamp the minimum delay close to a boundary.
    # Time alone cannot increment LOCAL. Its sole use here is to skip
    # redundant reads while the next tile is still being written.
    _load(a, AVAILABLE, 4)
    a.mov32_d(rx.TILE, 5)
    a.mov32_d(MIN_INTERVAL, 6)
    a.nop(5)
    a.sub(5, 4, 4)
    a.nop(5)
    # 62,400 M7 clocks per 24,576 bytes. Aim just past the edge with
    # 41/16 instead of 325/128 (at most 0.924 us late per whole tile).
    # A negative remainder still owes a partial tile after anchoring.
    # Keep its earlier wakeup and the original stopped-producer check.
    a.sub(5, 4, 12)
    a.shift(4, -1, 10, logical=True)
    a.shift(4, -4, 11, logical=True)
    a.add(4, 4, 4)
    a.nop(5)
    _negative(a, 12, "direct_interval_ready")
    a.add(10, 11, 10)
    a.nop(5)
    a.add(4, 10, 4)
    a.nop(5)
    a.label("direct_interval_ready")
    from . import unpack

    _load(a, unpack.DOUBLE, 10)
    _zero(a, 10, "direct_normal_interval")
    a.shift(4, -1, 4, logical=True)
    a.shift(6, -1, 6, logical=True)
    a.nop(5)
    a.label("direct_normal_interval")
    a.sub(4, 6, 5)
    a.nop(5)
    _negative(a, 5, "direct_soon")
    _store(a, INTERVAL, 4)
    _go(a, "direct_exit")
    a.label("direct_soon")
    _store(a, INTERVAL, 6)
    a.label("direct_exit")


def confirm(a: ca.CevaAsm) -> None:
    """Recheck a4 (DWT) and the independent stop latch just before acquisition."""
    _load(a, CLOCK, 5)
    a.sub(4, 5, 6)
    _half_limit(a, 5, 8)
    a.nop(5)
    _negative(a, 6, "rx_schedule")
    a.sub(5, 6, 5)
    a.nop(5)
    _negative(a, 5, "rx_schedule")
    _load(a, rx.GRANT, 8)
    rx._require_zero(a, 8, "rx_schedule")
