# SPDX-License-Identifier: GPL-3.0-or-later
"""Schedule the 30.72 MS/s receiver on CEVA until STOP or a fault.

The DSP samples the hardware cursor in direct.py. The M7 supplies the
clock, acknowledges completed records and requests shutdown. The resident
loop accepts no external sample pointer, length or frame position.
"""

from __future__ import annotations

import ceva_asm as ca

from . import ingest, layout, rate, scan, window
from . import ldpc_fast as ldpc

START = 35
STOP = 0xFFFFFFFF
RUNNING, STOPPED = 1, 2
BAD_START, BAD_GRANT, BAD_KERNEL, BAD_SLICE, NO_CP, NO_ACK, NO_DMA, BAD_ACK = range(0x81, 0x89)
TILE = rate.INPUT * 8
TILES = ingest.N3_Q3_RING_BYTES // TILE
MAX_SLICES = 1 + (98 + layout.PAIRS_PER_SLICE - 1) // layout.PAIRS_PER_SLICE + 11 * 30 + 2
MAX_BLOCKS = 300_000
MAX_IDLE = 4096
# A live M7 polls USB while the host drains a transfer. Its cycle counter
# keeps advancing even when it cannot release the outbox. Bound that lease
# separately from the frozen-heartbeat limit and the M7's 80 ms USB limit.
ACK_TIMEOUT_TICKS = 40 * 416_000
MAX_DMA_POLLS = 8192  # 16 issue packets per poll, never retry or consume a timed-out transfer
MAX_BATCH = 3  # read credits per producer observation; private slices consume spare credits
OUT, RESULT = 0x6C000, 0x6E000
BODY = RESULT + 8
RESUME_DMA = RESULT + 12
assert TILE == 0x6000 and TILES == 23 and MAX_SLICES == 346

# The only CP-written words. GRANT = epoch:8 | first tile:5 | complete tiles:19.
# Zero withdraws the grant. The all-ones sentinel aborts at a scheduling point.
COUNT_BITS = 19
ORIGIN_BITS = 24 - COUNT_BITS
assert MAX_BLOCKS < 1 << COUNT_BITS and TILES <= 1 << ORIGIN_BITS
BASE, SIZE = 0x6E040, 0xC0
GRANT, ACK, PULSE = range(BASE, BASE + 12, 4)
HEADER_SKIPS = BASE + 12  # DSP-owned counter outside the three CP writes
# DONE, JOB_* and OUTBOX stay stable until ACK. The next OP34 can use P.
(
    STATE,
    CLAIM,
    BLOCKS,
    SCANS,
    SLICES,
    PENDING,
    DROPS,
    DONE,
    JOB_BLOCK,
    JOB_LENGTH,
    JOB_TARGET,
    BEAT,
    WAITS,
    PEAK,
    GAPS,
    FLAGS,
) = range(BASE + 0x10, BASE + 0x50, 4)
# DSP-private scratch, cleared by the loader along with the publications.
(KERNEL, SOURCE, MODE, LEFT, LAST_PULSE, IDLE, BACKLOG, HELD) = range(BASE + 0x50, BASE + 0x70, 4)
PHY_COMMAND, ACK_WAIT = HELD + 4, HELD + 8
CACHED, SAVES = ACK_WAIT + 4, ACK_WAIT + 8
READY_COUNT, PACKED_SAVES, DMA_FENCE, ACK_SINCE = range(BASE + 0x80, BASE + 0x90, 4)
SLOTS = (BASE + 0x90, BASE + 0x94)
ACK_PEAK, ACK_LONG = BASE + 0x98, BASE + 0x9C
PACKED, SLOT_ADDR, META_ADDR = range(BASE + 0xA8, BASE + 0xB4, 4)
DMA_GRANT, DMA_LEFT = META_ADDR + 4, META_ADDR + 8
TX_READY = DMA_LEFT + 4
assert RESUME_DMA + 4 <= BASE and TX_READY + 4 <= BASE + SIZE <= scan.N3_Q3_SCAN_RESULT_DMEM
A0, A1, A2, A3, A4 = range(ingest.RPC_MBOX_A0_ADDR, ingest.RPC_MBOX_A4_ADDR + 4, 4)
W = window.N3_Q3_WINDOW_RESULT_DMEM
P = layout.N3_PHY_RESULT_DMEM
S = scan.N3_Q3_SCAN_RESULT_DMEM

# After FIR, keep four bits per axis for weak payloads. Pack four consecutive
# vectors into one vector of four nibbles per halfword. The full-precision
# path can claim banks 0..3 together. Two compact banks remain independent.
LOW, HIGH = 0x3FF00, 0x70000
BANK = (layout.N3_PHY_FRAME_SAMPLES + 63) & ~63
SPLIT = 2 * BANK
SECOND = 4 * layout.N3_PHY_FRAME_SAMPLES - SPLIT
PACKED_LR_END = ldpc.N3F_LR + ldpc.N3F_ACTIVE_EDGES * (3 * 64)
assert BANK == 16512
assert ldpc.N3F_WORK_END <= LOW and LOW + SPLIT <= layout.N3_PHY_SOFT_DMEM
assert P + layout.N3_PHY_RESULT_BYTES <= HIGH and SECOND <= SPLIT
assert PACKED_LR_END + BANK <= ldpc.N3F_Q  # only the packed LDPC body is linked
assert window.N3_Q3_WINDOW_DMEM + BANK * 4 <= layout.N3_PHY_CRC_SLICES
assert layout.N3_PHY_IQ_DMEM + BANK * 4 <= layout.RESIDENT_DECODED
FULL_LAYOUT = ((window.N3_Q3_WINDOW_DMEM, LOW, SPLIT), (window.N3_Q3_WINDOW_DMEM + SPLIT, HIGH, SECOND))

# Each tag owns 128 B of OP33 state and its 64 B result. The current live
# state is parked here only during the first PHY slice. Never use the stack.
WIN_STATE = window.N3_Q3_WINDOW_STATE_DMEM
META = HIGH + 3 * BANK
META_BYTES = 128 + window.RS_BYTES
LIVE_META = META + len(SLOTS) * META_BYTES
assert window.ST_BYTES <= 128 and WIN_STATE + 128 <= ingest.N3_Q3_INPUT_ADDR_DMEM
ACTIVE_BLOCK, ACTIVE_LENGTH, ACTIVE_TARGET = range(0x7C6C0, 0x7C6CC, 4)
OUTBOX = 0x7C700
assert window.RS_BYTES == 64 and LIVE_META + META_BYTES <= ACTIVE_BLOCK
assert ACTIVE_TARGET + 4 <= OUTBOX and OUTBOX + layout.N3_PHY_RESULT_BYTES <= 0x7D000
assert (P | OUTBOX | layout.N3_PHY_RESULT_BYTES) % 64 == 0

# Scalar helpers keep the register dependencies and branch delay slots explicit.
# r2 is scratch. _set also uses a0. _check uses a14 and a15.
_load = layout.load_word
_set = window._emit_store_const
_zero = window._branch_zero
_negative = window._branch_negative


def _store(a: ca.CevaAsm, addr: int, reg: int) -> None:
    a.mov32_r(addr, "r2")
    a.nop(3)
    a.stw(reg, 2)
    a.nop(1)


def _copy(a: ca.CevaAsm, src: int, dst: int) -> None:
    _load(a, src, 4)
    _store(a, dst, 4)


def _increment(a: ca.CevaAsm, addr: int, reg: int = 4) -> None:
    _load(a, addr, reg)
    a.add_imm(reg, 1, reg)
    a.nop(5)
    _store(a, addr, reg)


def _go(a: ca.CevaAsm, target: str) -> None:
    a.br(target)
    a.nop(2)


def _require_zero(a: ca.CevaAsm, reg: int, fail: str) -> None:
    label = f"rx_valid_{len(a.labels)}"
    _zero(a, reg, label)
    _go(a, fail)
    a.label(label)


def _check(a: ca.CevaAsm, addr: int, value: int) -> None:
    _load(a, addr, 14)
    a.mov32_d(value, 15)
    a.nop(5)
    a.sub(14, 15, 14)
    a.nop(5)
    _require_zero(a, 14, "rx_bad_kernel")


def _enter(a: ca.CevaAsm, op: int) -> None:
    # The command word stays 35 for the entire run. OP33 can invoke a nested
    # scan, so the scanner uses KERNEL for its return instead of the mailbox.
    _set(a, KERNEL, op)
    _go(a, {31: "do_n3_q3_ingest", 32: "do_n3_q3_scan", 33: "do_n3_q3_window", 34: "do_n3_q3_phy"}[op])


def _meta(a: ca.CevaAsm, *, save: bool, live: bool = False) -> None:
    """Copy OP33 state and result between the window and a selected record."""
    a.mov32_r(64, "s0")
    a.mov32_r(WIN_STATE, 0)
    a.mov32_r(W, 1)
    if live:
        a.mov32_r(LIVE_META, 2)
    else:
        _load(a, META_ADDR, 10)
        a.mov_d_to_r(2, 10)
    a.nop(4)
    for i, ptr in enumerate((0, 0, 1)):
        a.vlddw(ptr if save else 2, i, mode="s0")
    a.nop(1)
    for i, ptr in enumerate((0, 0, 1)):
        a.vstdw(i, 2 if save else ptr, mode="s0")
    a.nop(3)


def _resolve(a: ca.CevaAsm, *, save: bool) -> None:
    """Only assembler constants supply local addresses, never a mailbox word."""
    name = "save" if save else "load"
    from . import mrc

    for i, (tag, bank) in enumerate(zip(SLOTS, mrc.BANKS, strict=True)):
        if save:
            a.label(f"rx_save_{i}")
            _copy(a, HELD, tag)
        else:
            a.label(f"rx_load_{i}")
            _set(a, tag, 0)
        _set(a, SLOT_ADDR, bank)
        _set(a, META_ADDR, META + i * META_BYTES)
        _go(a, f"rx_{name}_selected")
    a.label(f"rx_{name}_selected")


def _save(a: ca.CevaAsm) -> None:
    """Bound the wait for a private decoder without stalling acquisition."""
    from . import mrc

    _zero(a, 7, "rx_background")
    for i in range(len(mrc.BANKS)):
        _load(a, SLOTS[i], 4)
        _zero(a, 4, f"rx_save_{i}")
    a.label("rx_overflow")
    a.sub_imm(7, 6, 6)
    a.nop(5)
    _negative(a, 6, "rx_background")
    _increment(a, DROPS)
    _go(a, "rx_rearm")
    _resolve(a, save=True)
    _meta(a, save=True)
    _increment(a, CACHED)
    _increment(a, SAVES)
    mrc.cache(a, pack=True)
    _increment(a, PACKED_SAVES)
    _go(a, "rx_rearm")
    return


def _oldest(a: ca.CevaAsm) -> None:
    """Select by original OP33 sequence, independent of buffer size."""
    # Both saved jobs precede the current ready sequence by < 2^31.
    _load(a, READY_COUNT, 4)
    a.mov32_d(0, 9)
    from . import mrc

    for index, tag in enumerate(SLOTS, 1):
        skip = f"rx_next_tag_{index}"
        _load(a, tag, 5)
        _zero(a, 5, skip)
        a.sub(4, 5, 6)
        a.nop(5)
        _negative(a, 6, skip)
        a.mov_a_to_a(4, 5)
        a.mov32_d(index, 9)
        a.nop(5)
        a.label(skip)
    _zero(a, 9, "rx_bad_kernel")
    _store(a, PENDING, 4)
    for i in range(len(SLOTS)):
        a.cmp_eq_imm4(9, i + 1, pr=0)
        a.nop(2)
        a.br(f"rx_load_{i}", cc="pr0")
        a.nop(2)
    _go(a, "rx_bad_kernel")
    _resolve(a, save=False)
    _meta(a, save=True, live=True)
    _meta(a, save=False)
    _set(a, PACKED, 1)
    if not getattr(a, "q3_wide", False):
        mrc.cache(a, pack=False)
    _go(a, "rx_snapshot")
    return


def _grant(a: ca.CevaAsm, owner: int = GRANT) -> None:
    """Validate the watermark once, then advance only the DSP's own cursor."""
    # Keep the sign bit clear. Direct long uses epoch:4 | origin:5 | count:22.
    bits = COUNT_BITS
    limit = MAX_BLOCKS
    assert limit + TILES < 1 << bits
    a.label("rx_schedule")
    _increment(a, BEAT)
    _load(a, GRANT, 5)
    a.add_imm(5, 1, 6)
    a.nop(5)
    _zero(a, 6, "rx_stop")
    if owner != GRANT:
        from . import direct

        # The only permitted M7 control transition is zero to STOP.
        _require_zero(a, 5, "rx_bad_grant")
        direct.sample(a, bits)
        _load(a, owner, 5)
    _negative(a, 5, "rx_bad_grant")
    _zero(a, 5, "rx_withdraw")
    a.shift(5, -(bits + ORIGIN_BITS), 7, logical=True)
    a.nop(5)
    _zero(a, 7, "rx_bad_grant")
    _load(a, CLAIM, 6)
    a.shift(5, -bits, 7, logical=True)
    a.shift(6, -bits, 8, logical=True)
    a.nop(5)
    a.sub(7, 8, 9)
    a.nop(5)
    _zero(a, 9, "rx_credit")
    # Reject rollback, epoch zero and any change of origin within an epoch.
    a.shift(7, -ORIGIN_BITS, 9, logical=True)
    a.shift(8, -ORIGIN_BITS, 10, logical=True)
    a.mov32_d((1 << ORIGIN_BITS) - 1, 11)
    a.nop(5)
    a.sub(9, 10, 9)
    a.shift(7, bits, 6, logical=True)
    a.band(7, 11)
    a.nop(5)
    _negative(a, 9, "rx_bad_grant")
    _zero(a, 9, "rx_bad_grant")
    a.mov32_d(ingest.RING.tiles - 1, 12)
    a.nop(5)
    a.sub(12, 11, 12)
    a.nop(5)
    _negative(a, 12, "rx_bad_grant")
    a.shift(11, 13, 9)
    a.shift(11, 14, 10)
    a.mov32_d(ingest.RING.base, 8)
    a.nop(5)
    a.add(9, 10, 9)
    a.nop(5)
    a.add(9, 8, 9)
    a.nop(5)
    _store(a, SOURCE, 9)
    _store(a, CLAIM, 6)
    _set(a, MODE, rate.GAP)
    # A saved half from the previous epoch is never contiguous.
    from . import unpack

    _set(a, unpack.HALF, 0)
    _load(a, BLOCKS, 4)
    _zero(a, 4, "rx_credit")
    _increment(a, GAPS)

    a.label("rx_credit")
    a.sub(5, 6, 7)
    a.nop(5)
    _negative(a, 7, "rx_bad_grant")
    a.mov32_d(ingest.RING.tiles // 2, 8)
    a.nop(5)
    a.sub(8, 7, 8)
    a.nop(5)
    _negative(a, 8, "rx_bad_grant")
    _load(a, PEAK, 8)
    a.sub(8, 7, 9)
    a.nop(5)
    _negative(a, 9, "rx_new_peak")
    _go(a, "rx_select")
    a.label("rx_new_peak")
    _store(a, PEAK, 7)
    _go(a, "rx_select")
    a.label("rx_withdraw")
    a.mov32_d(0, 7)
    a.nop(5)

    a.label("rx_select")
    _store(a, BACKLOG, 7)
    _load(a, TX_READY, 8)
    _zero(a, 8, "rx_select_job")
    _go(a, "rx_publish")
    a.label("rx_select_job")
    _load(a, CACHED, 8)
    _load(a, HELD, 4)
    a.bor(4, 8)
    a.nop(5)
    _zero(a, 8, "rx_no_held")
    _load(a, PENDING, 5)
    _zero(a, 5, "rx_try_start")
    a.label("rx_save_held")
    _zero(a, 4, "rx_no_held")
    _save(a)

    a.label("rx_no_held")
    _zero(a, 7, "rx_background")
    _load(a, MODE, 5)
    _zero(a, 5, "rx_bad_grant")
    # One producer observation can authorize several completed tiles. Recheck
    # the exact watermark after reading PULSE, in case CP withdrew/rebased
    # it during scheduling. Idle expires all spare credits. Each private
    # PHY slice spends one remaining credit, even when it performs no transfer.
    _load(a, CLAIM, 9)
    a.add(9, 7, 9)
    _load(a, PULSE, 4)
    a.label("rx_confirm_grant")
    if owner != GRANT:
        direct.confirm(a)
    _load(a, owner, 8)
    a.sub(8, 9, 6)
    a.nop(5)
    _zero(a, 6, "rx_check_batch")
    _go(a, "rx_schedule")
    a.label("rx_check_batch")
    _load(a, DMA_FENCE, 5)
    a.sub(4, 5, 6)
    a.nop(5)
    _zero(a, 6, "rx_continue_batch")
    _store(a, DMA_FENCE, 4)
    _store(a, DMA_GRANT, 8)
    _set(a, DMA_LEFT, MAX_BATCH - 1)
    _go(a, "rx_acquire")
    a.label("rx_continue_batch")
    _load(a, DMA_LEFT, 4)
    # A fourth read must wait for a new pulse. A private resume can still
    # run while the producer is late, just as it does with an empty ring.
    # It spends no further credit and cannot reopen the frozen grant.
    _zero(a, 4, "rx_background")
    _load(a, DMA_GRANT, 5)
    a.sub(8, 5, 6)
    a.nop(5)
    _zero(a, 6, "rx_next_credit")
    if owner != GRANT:
        # A new M7 pulse may arrive during scheduling or a slice. Its
        # first credit was then spent against the previous LOCAL value.
        # Only CEVA can update LOCAL. Use the remaining credits if the
        # independent cursor has since been checked at that same pulse.
        # This never resets DMA_LEFT or permits a fourth transfer.
        _load(a, direct.CLOCK, 5)
        _load(a, DMA_FENCE, 6)
        a.sub(5, 6, 6)
        a.nop(5)
        _zero(a, 6, "direct_rebind")
        _go(a, "rx_idle")
        a.label("direct_rebind")
        _store(a, DMA_GRANT, 8)
    else:
        _go(a, "rx_idle")
    a.label("rx_next_credit")
    a.sub_imm(4, 1, 4)
    a.nop(5)
    _store(a, DMA_LEFT, 4)
    a.label("rx_acquire")
    _copy(a, SOURCE, A0)
    _set(a, A1, OUT)
    _set(a, A2, rate.OUTPUT)
    _set(a, A3, RESULT)
    _copy(a, MODE, A4)
    _enter(a, 31)


def emit_dma_work(a: ca.CevaAsm) -> None:
    """Overlap one already-private OP34 step with one validated DDMA.

    No outstanding call frame or live registers cross the step. OP34 uses
    its own IQ, FFT and LDPC memory. OP32 and the OP33 header classifier
    share RAW with OP31 and must wait for the engine to become idle.
    """
    a.label("rx_dma_begin")
    _load(a, PENDING, 4)
    _zero(a, 4, "rx_dma_poll")
    # A finished private result may coexist with a new acquisition while
    # USB owns the previous result. Never run another slice on that result.
    _load(a, TX_READY, 4)
    _require_zero(a, 4, "rx_dma_poll")
    # Even the last authorized read can hide a private PHY slice. It has
    # already been issued. A zero balance still blocks the next transfer.
    _load(a, BACKLOG, 4)
    a.sub_imm(4, 3, 4)
    a.nop(5)
    _negative(a, 4, "rx_dma_work")
    _go(a, "rx_dma_poll")
    a.label("rx_dma_work")
    _set(a, RESUME_DMA, 1)
    _go(a, "rx_resume")
    a.label("rx_dma_return")
    _set(a, RESUME_DMA, 0)
    _set(a, KERNEL, 31)
    a.label("rx_dma_poll")


def emit_header_admission(a: ca.CevaAsm) -> None:
    """Admit an OP33 candidate before counting a classifier attempt."""
    a.label("rx_admit_header")
    _load(a, BACKLOG, 4)
    # 4R has 8.5 physical spans to the ambiguity boundary, versus 11.5.
    # Leave room for classification and the next producer observation.
    a.sub_imm(4, layout.HEADER_SHED_BACKLOG, 4)
    a.nop(5)
    _negative(a, 4, "n3sig_header_room")
    _go(a, "rx_skip_header")
    a.label("n3sig_header_room")


def emit_payload_route(a: ca.CevaAsm) -> None:
    """After FIR, bypass Q3 only inside a confirmed, contiguous payload.

    OP34 and its snapshot packer discard the low six bits per halfword.
    The old Q3 metadata there is needed only for acquisition, HT-SIG and
    the suffix used to find the next packet. Keep all three on that path.
    """
    full = "rx_quantize"
    _set(a, BODY, 0)
    _load(a, FLAGS, 4)
    _zero(a, 4, full)
    _load(a, MODE, 4)
    a.sub_imm(4, rate.GAP, 4)
    a.nop(5)
    _zero(a, 4, full)
    _load(a, WIN_STATE + window.ST_HEADER, 4)
    _zero(a, 4, full)
    _load(a, WIN_STATE + window.ST_NEXT_ADDR, 4)
    _load(a, SOURCE, 5)
    a.sub(4, 5, 6)
    a.nop(5)
    _zero(a, 6, "rx_body_contiguous")
    _go(a, full)
    a.label("rx_body_contiguous")
    _load(a, WIN_STATE + window.ST_TARGET, 4)
    _load(a, WIN_STATE + window.ST_FILLED, 5)
    a.mov32_d(rate.OUTPUT + 1, 6)
    a.sub(4, 5, 4)
    a.nop(5)
    a.sub(4, 6, 4)
    a.nop(5)
    _negative(a, 4, full)
    a.mov_r_r(1, 5)
    a.mov32_d(rate.CONTIG, 10)
    a.call_label("sub_n3_rate_count")
    a.nop(2)
    a.mov32_r(RESULT, 5)
    a.nop(3)
    # Dual payloads still need both projections. Only the acquisition
    # bits can be skipped. Keep BODY clear so OP33 appends packed U/V.
    _go(a, "mrc_pack_tile")
    a.label(full)


def _frontend(a: ca.CevaAsm) -> None:
    a.label("rx_after_31")
    _check(a, RESULT, rate.OUTPUT)
    _check(a, RESULT + 4, ingest.N3_Q3_RESULT_MAGIC)
    _load(a, MODE, 4)
    a.sub_imm(4, rate.GAP, 4)
    a.nop(5)
    _zero(a, 4, "rx_scan")
    _load(a, FLAGS, 4)
    _zero(a, 4, "rx_scan")
    # A partial preamble is not yet a confirmed HT frame. Keep the
    # current candidate in case the older header fails its checks.
    _load(a, W + window.RS_LENGTH, 5)
    _zero(a, 5, "rx_scan")
    _go(a, "rx_append")
    a.label("rx_scan")
    _set(a, A0, OUT)
    _set(a, A1, scan.N3_Q3_SCAN_DECODED_DMEM)
    _set(a, A2, rate.OUTPUT)
    _set(a, A3, S)
    _enter(a, 32)

    a.label("rx_after_32")
    _check(a, S, rate.OUTPUT)
    _check(a, S + 56, scan.N3_Q3_SCAN_RESULT_MAGIC)
    _increment(a, SCANS)
    _copy(a, S + 48, A3)
    _copy(a, S + 52, A4)
    _go(a, "rx_window")
    a.label("rx_append")
    _set(a, A3, -1)
    _set(a, A4, 0)
    a.label("rx_window")
    _copy(a, MODE, A0)
    _load(a, BODY, 4)
    _zero(a, 4, "rx_append_codes")
    _set(a, A1, rate.CONTIG)
    _go(a, "rx_window_size")
    a.label("rx_append_codes")
    _set(a, A1, ingest.N3_Q3_COMPACT_DMEM)
    a.label("rx_window_size")
    _set(a, A2, rate.OUTPUT)
    _enter(a, 33)

    a.label("rx_after_33")
    _check(a, W + window.RS_MAGIC, window.RESULT_MAGIC)
    _load(a, A0, 4)
    a.sub_imm(4, 2, 4)
    a.nop(5)
    _zero(a, 4, "rx_rearmed")
    _load(a, BLOCKS, 5)
    _load(a, W + window.RS_BLOCK_COUNT, 6)
    a.add_imm(5, 1, 5)
    a.nop(5)
    a.sub(5, 6, 7)
    a.nop(5)
    _require_zero(a, 7, "rx_bad_kernel")
    _store(a, BLOCKS, 5)
    a.label("rx_half_advance")
    _load(a, SOURCE, 4)
    a.mov32_d(TILE, 5)
    a.mov32_d(ingest.RING.end, 6)
    a.nop(5)
    a.add(4, 5, 4)
    a.nop(5)
    a.sub(4, 6, 7)
    a.nop(5)
    _zero(a, 7, "rx_wrap")
    _store(a, SOURCE, 4)
    _go(a, "rx_advance")
    a.label("rx_wrap")
    _set(a, SOURCE, ingest.RING.base)
    a.label("rx_advance")
    _increment(a, CLAIM)
    # Both watermarks are DSP-private. Subtract whole ring revolutions
    # together at a tile boundary, before count carry can touch origin.
    # SOURCE, the FIR history and the available credit count do not change.
    from . import direct

    period = ingest.RING.tiles * 4096
    assert period + 11 < 1 << COUNT_BITS
    a.mov32_d((1 << COUNT_BITS) - 1, 5)
    a.mov32_d(period, 6)
    a.nop(5)
    a.band(4, 5)
    a.nop(5)
    a.sub(5, 6, 5)
    a.nop(5)
    _negative(a, 5, "rx_same_lap")
    _load(a, direct.LOCAL, 7)
    a.sub(4, 6, 4)
    a.sub(7, 6, 7)
    a.nop(5)
    _store(a, CLAIM, 4)
    _store(a, direct.LOCAL, 7)
    a.label("rx_same_lap")
    from . import unpack

    _load(a, unpack.HALF, 4)
    _require_zero(a, 4, "rx_schedule")
    _set(a, MODE, rate.STEP)
    _load(a, W + window.RS_FLAGS, 4)
    _store(a, FLAGS, 4)
    _zero(a, 4, "rx_schedule")
    a.sub_imm(4, window.RS_FLAG_ACTIVE, 5)
    a.sub_imm(4, window.RS_FLAG_READY, 6)
    a.nop(5)
    _zero(a, 5, "rx_schedule")
    _require_zero(a, 6, "rx_bad_kernel")
    # A zero job token denotes an empty slot, including at wrap.
    _load(a, W + window.RS_SEQUENCE, 4)
    _zero(a, 4, "rx_skip_empty_tag")
    _go(a, "rx_have_tag")
    a.label("rx_skip_empty_tag")
    _set(a, WIN_STATE + window.ST_SEQUENCE, 1)
    _set(a, W + window.RS_SEQUENCE, 1)
    a.label("rx_have_tag")
    _copy(a, W + window.RS_SEQUENCE, HELD)
    _copy(a, HELD, READY_COUNT)
    _load(a, PENDING, 4)
    _zero(a, 4, "rx_schedule")
    _increment(a, WAITS)
    _go(a, "rx_schedule")

    a.label("rx_rearm")
    _set(a, A0, 2)
    _enter(a, 33)
    a.label("rx_rearmed")
    _check(a, W + window.RS_FLAGS, 0)
    _check(a, W + window.RS_FILLED, 0)
    _set(a, HELD, 0)
    _set(a, FLAGS, 0)
    _go(a, "rx_schedule")


def _charge_slice(a: ca.CevaAsm, owner: int = GRANT) -> None:
    """Keep a second complete tile usable across a short private slice.

    Charge the slice to the same budget as a tile. A first tile, one PHY
    step and a second tile can therefore run under one producer observation.
    A changed grant still requires a new pulse before a DDMA can start.
    """
    _load(a, PULSE, 4)
    _load(a, DMA_FENCE, 5)
    a.sub(4, 5, 6)
    a.nop(5)
    _zero(a, 6, "rx_debit")
    _store(a, DMA_FENCE, 4)
    _copy(a, owner, DMA_GRANT)
    _set(a, DMA_LEFT, MAX_BATCH - 1)
    _go(a, "rx_debited")
    a.label("rx_debit")
    _load(a, DMA_LEFT, 4)
    _zero(a, 4, "rx_debited")
    a.sub_imm(4, 1, 4)
    a.nop(5)
    _store(a, DMA_LEFT, 4)
    a.label("rx_debited")


def _wait_for_ack(a: ca.CevaAsm) -> None:
    """Keep both completed results immutable and service the sample ring.

    Only acquisition and the two existing snapshot slots may run until
    the matching ACK. The old spin limit is a diagnostic counter now.
    """
    _negative(a, 7, "rx_bad_ack")
    _load(a, ACK_WAIT, 4)
    _zero(a, 4, "rx_ack_first")
    _go(a, "rx_ack_clock")
    a.label("rx_ack_first")
    _copy(a, PULSE, ACK_SINCE)
    a.label("rx_ack_clock")
    _increment(a, ACK_WAIT)
    a.mov32_d(MAX_IDLE, 5)
    a.nop(5)
    a.sub(4, 5, 4)
    a.nop(5)
    _zero(a, 4, "rx_ack_long")
    _go(a, "rx_ack_elapsed")
    a.label("rx_ack_long")
    _increment(a, ACK_LONG)
    a.label("rx_ack_elapsed")
    _load(a, PULSE, 4)
    _load(a, ACK_SINCE, 5)
    a.sub(4, 5, 4)  # unsigned elapsed cycles, including DWT wrap
    a.mov32_d(ACK_TIMEOUT_TICKS - 1, 5)
    a.nop(5)
    _negative(a, 4, "rx_no_ack")
    a.sub(5, 4, 5)
    a.nop(5)
    _negative(a, 5, "rx_no_ack")
    _load(a, ACK_PEAK, 5)
    a.sub(5, 4, 5)
    a.nop(5)
    _negative(a, 5, "rx_ack_peak")
    _go(a, "rx_ack_service")
    a.label("rx_ack_peak")
    _store(a, ACK_PEAK, 4)
    a.label("rx_ack_service")
    _load(a, BACKLOG, 7)
    _zero(a, 7, "rx_idle")
    _load(a, HELD, 4)
    _go(a, "rx_save_held")


def _decoder(a: ca.CevaAsm, owner: int = GRANT) -> None:
    a.label("rx_drain")
    _load(a, PENDING, 4)
    _zero(a, 4, "rx_final_ack")
    _go(a, "rx_resume")
    a.label("rx_final_ack")
    _load(a, DONE, 5)
    _load(a, ACK, 6)
    a.sub(5, 6, 7)
    a.nop(5)
    _zero(a, 7, "rx_stop")
    _go(a, "rx_wait_ack")
    # Wait only when a second completion needs the still unacknowledged
    # outbox. Acquisition and private OP34 slices can overlap the first ACK.
    a.label("rx_publish")
    _load(a, DONE, 5)
    _load(a, ACK, 6)
    a.sub(5, 6, 7)
    a.nop(5)
    _zero(a, 7, "rx_commit")
    a.label("rx_wait_ack")
    _wait_for_ack(a)

    a.label("rx_commit")
    _load(a, PENDING, 4)
    a.sub(4, 5, 6)
    a.nop(5)
    _negative(a, 6, "rx_bad_slice")
    _zero(a, 6, "rx_bad_slice")
    _copy(a, ACTIVE_BLOCK, JOB_BLOCK)
    _copy(a, ACTIVE_LENGTH, JOB_LENGTH)
    _copy(a, ACTIVE_TARGET, JOB_TARGET)
    a.mov32_r(64, "s0")
    a.mov32_r(P, "r0")
    a.mov32_r(OUTBOX, "r1")
    a.nop(3)
    # The result page is 26 vectors. Never round it up into a cache bank.
    for start in range(0, layout.N3_PHY_RESULT_BYTES, 8 * 64):
        count = min(8, (layout.N3_PHY_RESULT_BYTES - start) // 64)
        for i in range(count):
            a.vlddw(0, i, mode="s0")
        a.nop(max(0, 4 - count))
        for i in range(count):
            a.vstdw(i, 1, mode="s0")
    if getattr(a, "q3_wide", False):
        from . import ht40

        ht40.commit(a)
    else:
        from . import handoff

        handoff.commit(a)
    _load(a, PENDING, 4)
    _set(a, TX_READY, 0)
    _set(a, PENDING, 0)
    _set(a, ACK_WAIT, 0)
    _store(a, DONE, 4)
    _go(a, "rx_schedule")

    a.label("rx_try_start")
    _load(a, DONE, 5)
    _load(a, ACK, 6)
    a.sub(5, 6, 7)
    a.nop(5)
    _negative(a, 7, "rx_bad_ack")
    _set(a, LEFT, MAX_SLICES)
    _set(a, PHY_COMMAND, layout.PHY_START)
    _load(a, CACHED, 4)
    _zero(a, 4, "rx_direct")
    _oldest(a)
    a.label("rx_direct")
    _copy(a, HELD, PENDING)
    a.label("rx_snapshot")
    _copy(a, W + window.RS_BLOCK_COUNT, ACTIVE_BLOCK)
    _copy(a, W + window.RS_LENGTH, ACTIVE_LENGTH)
    _copy(a, W + window.RS_TARGET, ACTIVE_TARGET)
    if getattr(a, "q3_wide", False):
        ht40.snapshot(a)
    else:
        _go(a, "rx_slice")

    a.label("rx_background")
    _load(a, PENDING, 4)
    _zero(a, 4, "rx_idle")
    _load(a, TX_READY, 4)
    _require_zero(a, 4, "rx_idle")
    a.label("rx_resume")
    _set(a, PHY_COMMAND, layout.PHY_RESUME)
    a.label("rx_slice")
    _load(a, LEFT, 4)
    _zero(a, 4, "rx_bad_slice")
    a.sub_imm(4, 1, 4)
    a.nop(5)
    _store(a, LEFT, 4)
    # The LDPC leaf reuses A0..A3 for its own arguments.
    _copy(a, PHY_COMMAND, A0)
    _copy(a, PENDING, A1)
    _charge_slice(a, owner)
    _enter(a, 34)

    a.label("rx_after_34")
    _increment(a, SLICES)
    _load(a, PENDING, 4)
    _load(a, P + layout.RS_FLAGS, 5)
    a.sub(4, 5, 6)
    a.nop(5)
    _require_zero(a, 6, "rx_bad_slice")
    _load(a, P, 6)
    a.mov32_d(layout.N3_PHY_PENDING_MAGIC, 7)
    a.nop(5)
    a.sub(6, 7, 7)
    a.nop(5)
    _zero(a, 7, "rx_pending")
    _check(a, P, layout.N3_PHY_RESULT_MAGIC)
    _check(a, P + layout.RS_PHASE, 0)
    _check(a, PHY_COMMAND, layout.PHY_RESUME)
    # Freeze the private result until its predecessor has been consumed.
    _set(a, TX_READY, 1)
    a.label("rx_slice_return")
    _load(a, RESUME_DMA, 4)
    _zero(a, 4, "rx_schedule")
    _go(a, "rx_dma_return")

    a.label("rx_pending")
    _load(a, P + layout.RS_PHASE, 5)
    a.mov32_d(5, 6)
    a.nop(5)
    a.sub(6, 5, 6)
    a.nop(5)
    _zero(a, 5, "rx_bad_slice")
    _negative(a, 6, "rx_bad_slice")
    _load(a, PHY_COMMAND, 4)
    a.sub_imm(4, layout.PHY_RESUME, 4)
    a.nop(5)
    _zero(a, 4, "rx_slice_return")
    _check(a, P + layout.RS_PHASE, 1)
    if getattr(a, "q3_wide", False):
        a.label("wide_release")
    _load(a, CACHED, 4)
    _zero(a, 4, "rx_rearm")
    # The first slice now owns private IQ. Resume acquisition from exactly
    # the live state interrupted above, including any younger READY.
    _meta(a, save=False, live=True)
    _set(a, PACKED, 0)
    a.label("rx_restored")
    _load(a, CACHED, 4)
    a.sub_imm(4, 1, 4)
    a.nop(5)
    _store(a, CACHED, 4)
    _go(a, "rx_schedule")


def emit(a: ca.CevaAsm) -> None:
    a.sub_imm(1, START, 4)
    a.nop(5)
    _require_zero(a, 4, "rx_bad_start")
    _load(a, STATE, 4)
    _require_zero(a, 4, "rx_bad_start")
    _set(a, STATE, RUNNING)
    if getattr(a, "q3_wide", False):
        from . import ht40

        ht40.start(a)
    _set(a, RESUME_DMA, 0)
    from . import direct

    direct.init(a)
    _grant(a, direct.LOCAL)
    _frontend(a)
    _decoder(a, direct.LOCAL)

    a.label("rx_skip_header")
    _increment(a, HEADER_SKIPS)
    _go(a, "n3_q3_header_miss")

    # A stalled supervisor cannot leave an infinite spin waiting on an
    # input tile or a result ACK. Pending work is itself slice-bounded.
    a.label("rx_idle")
    _set(a, DMA_LEFT, 0)
    _load(a, PULSE, 4)
    _load(a, LAST_PULSE, 5)
    a.sub(4, 5, 6)
    a.nop(5)
    _zero(a, 6, "rx_wait")
    _store(a, LAST_PULSE, 4)
    _set(a, IDLE, 0)
    _go(a, "rx_schedule")
    a.label("rx_wait")
    _increment(a, IDLE)
    a.mov32_d(MAX_IDLE, 5)
    a.nop(5)
    a.sub(4, 5, 4)
    a.nop(5)
    _zero(a, 4, "rx_no_cp")
    _go(a, "rx_schedule")

    for name, value in (
        ("rx_stop", STOPPED),
        ("rx_bad_start", BAD_START),
        ("rx_bad_grant", BAD_GRANT),
        ("rx_bad_kernel", BAD_KERNEL),
        ("rx_bad_slice", BAD_SLICE),
        ("rx_no_cp", NO_CP),
        ("rx_no_ack", NO_ACK),
        ("rx_no_dma", NO_DMA),
        ("rx_bad_ack", BAD_ACK),
    ):
        a.label(name)
        _set(a, STATE, value)
        _go(a, "rx_exit")


def emit_return(a: ca.CevaAsm) -> None:
    """Return from a kernel to the resident program, never to CP polling."""
    _load(a, A4, 4)  # scalar return, saved by the standard epilogue
    _require_zero(a, 4, "rx_bad_kernel")
    _load(a, KERNEL, 4)
    a.sub_imm(4, 30, 4)
    a.nop(5)
    for index in range(4):
        a.cmp_eq_imm4(4, index + 1, pr=index)
    a.nop(2)
    for index in range(4):
        a.br(f"rx_after_{31 + index}", cc=f"pr{index}")
        a.nop(2)
    _go(a, "rx_bad_kernel")
    a.label("rx_exit")
