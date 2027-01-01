# SPDX-License-Identifier: GPL-3.0-or-later
"""Clean-room N3 CEVA-XC Q3 packet-window accumulator.

OP32 reports an exact first L-LTF sample relative to one OP31 block.  The
longest MCS1/STBC1/LDPC1 target frame is 16,480 samples long and the L-LTF
starts at frame offset 192, so a detected frame begins at exact_start - 192.
The receiver-only image selects the target length from both HT-SIG
symbols as soon as the first 560 samples are contiguous.

OP33 keeps an unpacked Q3 history in otherwise-unused low local DMEM and
appends blocks across that boundary.  The full window occupies
`0x00002000..0x00012180`; constants and FFT tables start at `0x00014000`, so
the PHY can decode 16 samples per vector directly from this array.

OP33 arguments:
  a0 = command: 0 reset state, 1 advance one block, 2 re-arm a consumed window
                3 advance after a producer discontinuity, even at the same address
  a1 = local DMEM unpacked Q3 block (4 B/sample)
  a2 = block sample count
  a3 = exact first L-LTF start, or 0xffffffff
  a4 = exact integer score, or 0

The handler owns fixed local DMEM regions:
  state       0x0006f800 (96 bytes, clean-room private state)
  join        0x0002c000 (previous suffix and current block)
  scan        0x0006f100 (private boundary scan result)
  result      0x0006f900 (64 bytes, completion tuple for CP)
  frame       0x00002000 (16,480 x u32 Q3 codes, ready for PHY decode)

State is explicitly reset by an OP33 command 0 when needed, and also
self-resets when its state magic is absent on the first real block.  The
handler never trusts residual DMEM.
"""

from __future__ import annotations

import ceva_asm as ca

from . import ingest, scan
from .profiles import HEADER_SAMPLES

RPC_MBOX_A0_ADDR = 0x00000108
RPC_MBOX_A1_ADDR = 0x0000010C
RPC_MBOX_A2_ADDR = 0x00000110
RPC_MBOX_A3_ADDR = 0x00000114
RPC_MBOX_A4_ADDR = 0x00000118

OP_N3_Q3_WINDOW = 33
ADVANCE_AFTER_GAP = 3

N3_Q3_FRAME_SAMPLES = 16_480
N3_Q3_FRAME_LTF_OFFSET = 192
N3_Q3_FRAME_MAX_BLOCK = 2048
N3_Q3_WINDOW_DMEM = 0x00002000
N3_Q3_WINDOW_STATE_DMEM = 0x0006F800
N3_Q3_WINDOW_RESULT_DMEM = 0x0006F900
# This receive-only trace survives a gap. It is outside the OP33 state, the
# last OP31 source address and the OP33 result. No trace word drives a search.
DIAG_DMEM = 0x0006F420
TRACE = DIAG_DMEM + 64
TR_ATTEMPTS, TR_HEADERS, TR_PEAK, TR_SCORE = range(0, 16, 4)
TR_LENGTH, TR_CFO, TR_SIGNS = 16, 20, 24
TR_START, TR_EXACT = 40, 44
SPLIT_TEST = TRACE + 48
PEAKS = SPLIT_TEST + 32
PEAK_COUNT = 2
# Use two former peak slots to track short-frame admission and decoder
# failures. A 116-byte header alone does not establish a WFB session.
OUTCOMES = PEAKS + 32 * PEAK_COUNT
HT_116, HT_LONG, DONE_116, FCS_116, BAD_FCS = range(OUTCOMES, OUTCOMES + 20, 4)
BAD_WORD = OUTCOMES + 20
SIG_HIST = BAD_WORD + 11 * 4
assert SIG_HIST - DIAG_DMEM == 0x110
SIG_SOFT = SIG_HIST + 15 * 4
SIG_DISTANCE = SIG_SOFT + 4
SIG_ABS = SIG_DISTANCE + 6 * 4
LLR_TAG = SIG_ABS + 2 * 4
LLR_ABS = LLR_TAG + 5 * 4
PHY_TEST = LLR_ABS + 3 * 4
assert PHY_TEST == DIAG_DMEM + 0x190
MIRROR_ATTEMPTS = PHY_TEST + 64
MIRROR_HEADERS = MIRROR_ATTEMPTS + 4
SIG_SCORE = MIRROR_HEADERS + 4
SIG_ATTEMPT = SIG_SCORE + 4
SIG_PRODUCTS = SIG_ATTEMPT + 4
SIG_BYTES = 2 * 64 * 4
DIAG_BYTES = SIG_PRODUCTS + SIG_BYTES - DIAG_DMEM
assert SIG_PRODUCTS % 64 == 0 and DIAG_BYTES + 16 <= 0x400
JOIN_DMEM = 0x0002C000
JOIN_SCAN_DMEM = scan.N3_Q3_JOIN_SCAN_DMEM
assert JOIN_SCAN_DMEM + scan.N3_Q3_SCAN_RESULT_BYTES <= DIAG_DMEM
assert DIAG_DMEM + DIAG_BYTES <= N3_Q3_WINDOW_STATE_DMEM
assert ingest.N3_Q3_INPUT_ADDR_DMEM + 4 <= N3_Q3_WINDOW_RESULT_DMEM
assert ingest.N3_Q3_END_PTR + 4 <= N3_Q3_WINDOW_RESULT_DMEM
SEARCH_SAMPLES = scan.N3_Q3_SCAN_EXACT_HI + 128
HISTORY = SEARCH_SAMPLES + scan.N3_Q3_SCAN_EXACT_HI - scan.N3_Q3_SCAN_EXACT_LO
assert JOIN_DMEM + 2 * N3_Q3_FRAME_MAX_BLOCK * 4 <= 0x30000
assert scan.N3_Q3_SCAN_DECODED_DMEM + 4 * (N3_Q3_FRAME_MAX_BLOCK + HISTORY) <= scan.N3_Q3_SCAN_CORR_DMEM

ST_BLOCK_COUNT = 0x00
ST_EXACT_COUNT = 0x04
ST_READY = 0x08
ST_ACTIVE = 0x0C
ST_SEQUENCE = 0x10
ST_FILLED = 0x14
ST_TARGET = 0x18
ST_TAIL_WORD = 0x1C
# The unpacked receiver has no partial packed word. Latch the winner
# through OP34's initial IQ snapshot, independently of the next scan.
ST_MIRROR = ST_TAIL_WORD
ST_TAIL_COUNT = 0x20
ST_OVERRUNS = 0x24
ST_LAST_EXACT_START = 0x28
ST_LAST_EXACT_SCORE = 0x2C
ST_TMP_SOURCE = 0x30
ST_TMP_COUNT = 0x34
ST_TMP_EXACT = 0x38
ST_TMP_SCORE = 0x3C
ST_TMP_SOURCE_START = 0x40
ST_TMP_COPY = 0x44
ST_MAGIC = 0x48
ST_NEXT_ADDR = 0x4C
ST_HISTORY = 0x50
ST_HEADER = 0x54
ST_QUIET = 0x58
ST_PROBE = 0x5C
ST_BYTES = 0x60
# The autonomous receiver can try both a boundary candidate and a
# different candidate wholly inside the current tile. Scratch is valid
# only for one call and stays below the independent OP31 cursor.
ALTERNATE = (ST_TMP_SOURCE, ST_TMP_COUNT, ST_TMP_EXACT, ST_TMP_SCORE, ST_MIRROR)
ALT_SCORE = ST_BYTES + ALTERNATE.index(ST_TMP_SCORE) * 4
assert ST_BYTES + len(ALTERNATE) * 4 <= 128
assert N3_Q3_WINDOW_STATE_DMEM + 128 <= ingest.N3_Q3_INPUT_ADDR_DMEM

RS_BLOCK_COUNT = 0x00
RS_FLAGS = 0x04
RS_SEQUENCE = 0x08
RS_FILLED = 0x0C
RS_TARGET = 0x10
RS_EXACT_COUNT = 0x14
RS_OVERRUNS = 0x18
RS_LAST_EXACT_START = 0x1C
RS_LAST_EXACT_SCORE = 0x20
RS_SOURCE_START = 0x24
RS_COPY_COUNT = 0x28
RS_TAIL_COUNT = 0x2C
RS_MAGIC = 0x30
RS_LENGTH = 0x34
RS_BYTES = 0x40

RS_FLAG_READY = 1 << 0
RS_FLAG_ACTIVE = 1 << 1
RS_FLAG_ERROR = 1 << 2

STATE_MAGIC = 0x31573253  # little-endian "S2W1"
RESULT_MAGIC = 0x47573253  # little-endian "S2WG"


def _emit_load_state(asm: ca.CevaAsm, offset: int, dreg: int) -> None:
    asm.mov32_r(N3_Q3_WINDOW_STATE_DMEM + offset, "r2")
    asm.nop(3)
    asm.ldw(2, dreg, post_inc=False)
    asm.nop(5)


def _emit_store_state(asm: ca.CevaAsm, offset: int, dreg: int) -> None:
    asm.mov32_r(N3_Q3_WINDOW_STATE_DMEM + offset, "r2")
    asm.nop(3)
    asm.stw(dreg, 2, post_inc=False)
    asm.nop(1)


def _emit_store_result(asm: ca.CevaAsm, offset: int, dreg: int) -> None:
    asm.mov32_r(N3_Q3_WINDOW_RESULT_DMEM + offset, "r2")
    asm.nop(3)
    asm.stw(dreg, 2, post_inc=False)
    asm.nop(1)


def _emit_store_const(asm: ca.CevaAsm, address: int, value: int) -> None:
    asm.mov32_r(address, "r2")
    asm.mov32_d(value, 0)
    asm.nop(5)
    asm.stw(0, 2, post_inc=False)
    asm.nop(1)


def _branch_negative(asm: ca.CevaAsm, reg: int, target: str) -> None:
    asm.mov_d_to_r(8, reg)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(target, cc="prs0")
    asm.nop(2)


def _branch_zero(asm: ca.CevaAsm, reg: int, target: str) -> None:
    asm.cmp_eq_zero(reg, pr=0)
    asm.nop(2)
    asm.br(target, cc="pr0")
    asm.nop(2)


def _emit_copy_vectors(
    asm: ca.CevaAsm,
    label: str,
    count: int,
    *,
    spaced: bool = True,
) -> None:
    """Copy floor(count/16) vectors forward from r0 to r1. Clobbers a10."""
    asm.mov32_r(64, "s0")
    asm.shift(count, -4, 10, logical=True)
    asm.nop(5)
    _branch_zero(asm, 10, label + "_done")
    asm.sub_imm(10, 1, 10)
    asm.nop(7)
    asm.mov_lci0(10)
    asm.nop(3)
    asm.bkrep(label + "_end")
    asm.vlddw(0, "vi0", mode="s0")
    if spaced:
        # An unaligned frame may start or end on any word of a vector.
        asm.nop(3)
    asm.label(label + "_end")
    asm.vstdw("vi0", 1, mode="s0")
    asm.nop(4 if spaced else 2)
    asm.label(label + "_done")


def _emit_append(asm: ca.CevaAsm, adaptive: bool, *, stock_tile: bool = False) -> None:
    """a0 = unpacked source, a1 = sample count; copy u32 Q3 codes to the window."""
    label = "sub_n3_q3_window_append"
    loop_end = f"{label}_loop_end"

    asm.label(label)
    asm.mov_a_to_a(12, 1)  # original sample count
    asm.mov_d_to_r(0, 0)  # r0 = source Q3 words
    _emit_load_state(asm, ST_FILLED, 4)
    asm.mov32_d(N3_Q3_WINDOW_DMEM, 7)
    asm.shift(4, 2, 8, logical=True)  # filled * 4
    asm.nop(5)
    asm.add(7, 8, 7)
    asm.nop(5)
    asm.mov_d_to_r(1, 7)  # r1 = destination Q3 word
    if stock_tile:
        # All 125 vectors are valid, even at an unaligned destination.
        # Keep five loads ahead of the stores. Never round up a partial tile.
        from . import rate

        assert rate.OUTPUT == 25 * 5 * 16
        asm.mov32_d(rate.OUTPUT, 10)
        asm.nop(5)
        asm.sub(12, 10, 10)
        asm.nop(5)
        _branch_zero(asm, 10, label + "_tile")
        asm.br(label + "_partial")
        asm.nop(2)
        asm.label(label + "_tile")
        asm.mov32_r(64, "s0")
        asm.mov32_d(24, 10)
        asm.nop(7)
        asm.mov_lci0(10)
        asm.nop(3)
        asm.bkrep(label + "_tile_end")
        for i in range(5):
            asm.vlddw(0, i, mode="s0")
        for i in range(5):
            if i == 4:
                asm.label(label + "_tile_end")
            asm.vstdw(i, 1, mode="s0")
        asm.nop(4)
        asm.br(label + "_done")
        asm.nop(2)
        asm.label(label + "_partial")
    _emit_copy_vectors(asm, label + "_vec", 12, spaced=adaptive)
    asm.mov_a_to_a(9, 12)
    asm.mov32_d(15, 10)
    asm.nop(5)
    asm.band(10, 9)
    asm.nop(5)
    _branch_zero(asm, 9, label + "_done")
    asm.sub_imm(9, 1, 10)
    asm.nop(7)
    asm.mov_lci0(10)
    asm.nop(3)
    asm.bkrep(loop_end)
    asm.ldw(0, 4, post_inc=True, unsigned=False)
    asm.nop(5)
    asm.label(loop_end)
    asm.stw(4, 1, post_inc=True)
    asm.nop(2)

    asm.label(label + "_done")
    _emit_load_state(asm, ST_FILLED, 4)
    asm.add(4, 12, 4)
    asm.nop(5)
    _emit_store_state(asm, ST_FILLED, 4)
    asm.ret()
    asm.nop(2)


def _emit_init(asm: ca.CevaAsm) -> None:
    asm.label("sub_n3_q3_window_reset")
    asm.mov32_d(0, 0)
    asm.mov32_r(N3_Q3_WINDOW_STATE_DMEM, "r0")
    asm.nop(5)
    for _ in range(ST_BYTES // 4):
        asm.stw(0, 0, post_inc=True)
    asm.nop(2)
    asm.mov32_r(N3_Q3_WINDOW_RESULT_DMEM, "r0")
    asm.nop(3)
    for _ in range(RS_BYTES // 4):
        asm.stw(0, 0, post_inc=True)
    asm.nop(2)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_TARGET, N3_Q3_FRAME_SAMPLES)
    _emit_store_const(asm, N3_Q3_WINDOW_RESULT_DMEM + RS_TARGET, N3_Q3_FRAME_SAMPLES)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_MAGIC, STATE_MAGIC)
    _emit_store_const(asm, N3_Q3_WINDOW_RESULT_DMEM + RS_MAGIC, RESULT_MAGIC)
    asm.ret()
    asm.nop(2)


def _emit_rearm(asm: ca.CevaAsm) -> None:
    """Clear the consumed window while preserving monotonic counters."""
    for offset in (
        ST_READY,
        ST_ACTIVE,
        ST_FILLED,
        ST_TAIL_WORD,
        ST_TAIL_COUNT,
        ST_TMP_SOURCE,
        ST_TMP_COUNT,
        ST_TMP_EXACT,
        ST_TMP_SCORE,
        ST_TMP_SOURCE_START,
        ST_TMP_COPY,
        ST_HEADER,
    ):
        _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + offset, 0)
    _emit_store_const(
        asm,
        N3_Q3_WINDOW_STATE_DMEM + ST_TARGET,
        N3_Q3_FRAME_SAMPLES,
    )
    _emit_store_const(
        asm,
        N3_Q3_WINDOW_STATE_DMEM + ST_MAGIC,
        STATE_MAGIC,
    )


def _emit_publish(asm: ca.CevaAsm) -> None:
    """Copy the authoritative state into the CP-visible result record."""
    asm.label("n3_q3_window_publish")
    for source, dest in (
        (ST_BLOCK_COUNT, RS_BLOCK_COUNT),
        (ST_SEQUENCE, RS_SEQUENCE),
        (ST_FILLED, RS_FILLED),
        (ST_TARGET, RS_TARGET),
        (ST_HEADER, RS_LENGTH),
        (ST_EXACT_COUNT, RS_EXACT_COUNT),
        (ST_OVERRUNS, RS_OVERRUNS),
        (ST_LAST_EXACT_START, RS_LAST_EXACT_START),
        (ST_LAST_EXACT_SCORE, RS_LAST_EXACT_SCORE),
        (ST_TAIL_COUNT, RS_TAIL_COUNT),
    ):
        _emit_load_state(asm, source, 4)
        _emit_store_result(asm, dest, 4)

    # flags = ready | (active << 1)
    _emit_load_state(asm, ST_READY, 4)
    _emit_load_state(asm, ST_ACTIVE, 5)
    asm.shift(5, 1, 5, logical=True)
    asm.nop(5)
    asm.bor(5, 4)
    asm.nop(5)
    _emit_store_result(asm, RS_FLAGS, 4)

    _emit_load_state(asm, ST_TMP_SOURCE_START, 4)
    _emit_store_result(asm, RS_SOURCE_START, 4)
    _emit_load_state(asm, ST_TMP_COPY, 4)
    _emit_store_result(asm, RS_COPY_COUNT, 4)

    # Publish completion magic last.
    _emit_store_const(asm, N3_Q3_WINDOW_RESULT_DMEM + RS_MAGIC, RESULT_MAGIC)
    asm.br("n3_q3_window_done")
    asm.nop(2)


def _emit_continuity(asm: ca.CevaAsm) -> None:
    """Consume OP31's address once and compare with the expected ring cursor."""
    asm.mov32_r(ingest.N3_Q3_INPUT_ADDR_DMEM, "r0")
    asm.mov32_d(0, 7)
    asm.nop(5)
    asm.ldw(0, 6, post_inc=False)
    asm.stw(7, 0, post_inc=False)
    _emit_load_state(asm, ST_NEXT_ADDR, 5)
    asm.sub(6, 5, 4)
    asm.nop(5)
    _branch_zero(asm, 4, "n3_q3_input_contiguous")
    for offset in (ST_HISTORY, ST_ACTIVE, ST_FILLED, ST_HEADER):
        _emit_store_state(asm, offset, 7)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_TARGET, N3_Q3_FRAME_SAMPLES)
    asm.label("n3_q3_input_contiguous")
    # Standalone OP33 callers provide exact timing without a preceding
    # ingest. Preserve the original single-block ABI for those callers.
    _branch_zero(asm, 6, "n3_q3_input_save")
    _emit_load_state(asm, ST_TMP_COUNT, 4)
    # The join scratch is copied in full 16-sample vectors.
    asm.mov32_d(15, 5)
    asm.nop(5)
    asm.band(4, 5)
    asm.nop(5)
    _branch_zero(asm, 5, "n3_q3_input_aligned")
    asm.br("n3_q3_window_err_range")
    asm.nop(2)
    asm.label("n3_q3_input_aligned")
    asm.shift(4, 3, 4)
    asm.mov32_r(ingest.N3_Q3_EXTRA_BYTES, "r0")
    asm.nop(3)
    asm.ldw(0, 5, post_inc=False)
    asm.nop(5)
    asm.add(4, 5, 4)
    asm.mov32_d(ingest.RING.end, 5)
    asm.nop(5)
    asm.add(6, 4, 7)
    asm.nop(5)
    asm.sub(7, 5, 4)
    asm.nop(5)
    _branch_zero(asm, 4, "n3_q3_input_wrap")
    asm.br("n3_q3_input_save")
    asm.nop(2)
    asm.label("n3_q3_input_wrap")
    asm.mov32_d(ingest.RING.base, 7)
    asm.nop(5)
    asm.label("n3_q3_input_save")
    _emit_store_state(asm, ST_NEXT_ADDR, 7)


def _emit_require_full_search(asm: ca.CevaAsm, result: int, missing: str) -> None:
    """Reject a clipped L-LTF search: the preceding peak is 64 samples early."""
    asm.mov32_r(result, "r0")
    asm.mov32_r(result + 0x10, "r1")
    asm.mov32_d(SEARCH_SAMPLES, 5)
    asm.nop(4)
    asm.ldw(0, 6, post_inc=False)
    asm.ldw(1, 7, post_inc=False)
    asm.nop(5)
    asm.sub(6, 7, 6)
    asm.nop(5)
    asm.sub(6, 5, 6)
    asm.nop(5)
    _branch_negative(asm, 6, missing)


def _latch_orientation(asm: ca.CevaAsm) -> None:
    _emit_load_state(asm, scan.N3_Q3_SCAN_MIRROR_DMEM - N3_Q3_WINDOW_STATE_DMEM, 0)
    _emit_store_state(asm, ST_MIRROR, 0)


def _save_alternate(asm: ca.CevaAsm, *, active: bool) -> None:
    for i, field in enumerate(ALTERNATE):
        if active and field == ST_MIRROR:
            # The latched mirror belongs to the older partial candidate.
            field = scan.N3_Q3_SCAN_MIRROR_DMEM - N3_Q3_WINDOW_STATE_DMEM
        _emit_load_state(asm, field, 5)
        _emit_store_state(asm, ST_BYTES + 4 * i, 5)


def _emit_join(
    asm: ca.CevaAsm,
    accept: str,
    publish: str,
    adaptive: bool,
) -> None:
    """Search the retained suffix first, leaving the public OP32 tuple intact."""
    current = "n3_q3_use_current"
    retain = "n3_q3_retain"
    _latch_orientation(asm)
    _emit_load_state(asm, ST_NEXT_ADDR, 4)
    _branch_zero(asm, 4, accept)
    # A prior full-length suffix with no coarse candidates certifies the
    # old side of the join. Consume the proof once. Any accepted frame
    # clears it, even when its header later fails.
    _emit_load_state(asm, ST_QUIET, 11)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_QUIET, 0)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_PROBE, 0)
    _emit_load_state(asm, ST_HISTORY, 4)
    _branch_zero(asm, 4, current)

    # Preserve all current samples in the joined array for a potential
    # frame start. Only the first HISTORY new samples need scanning.
    _emit_load_state(asm, ST_TMP_SOURCE, 5)
    _emit_load_state(asm, ST_TMP_COUNT, 6)
    asm.mov32_d(JOIN_DMEM, 0)
    asm.shift(4, 2, 7)
    asm.mov_d_to_r(0, 5)
    asm.nop(5)
    asm.add(0, 7, 7)
    asm.nop(5)
    asm.mov_d_to_r(1, 7)
    _emit_copy_vectors(asm, "n3_q3_join", 6, spaced=adaptive)
    asm.mov32_d(HISTORY, 5)
    asm.nop(5)
    asm.sub(6, 5, 7)
    asm.nop(5)
    _branch_negative(asm, 7, "n3_q3_short_head")
    asm.mov32_r(scan.N3_Q3_SCAN_ROUGH_DMEM, "r2")
    asm.nop(3)
    asm.ldw(2, 7)
    asm.nop(5)
    _branch_zero(asm, 7, "n3_q3_quiet")
    asm.br("n3_q3_long_head")
    asm.nop(2)
    asm.label("n3_q3_quiet")
    asm.mov32_d(1, 7)
    asm.nop(5)
    _emit_store_state(asm, ST_QUIET, 7)
    _branch_zero(asm, 11, "n3_q3_long_head")
    asm.sub(4, 5, 8)
    asm.nop(5)
    _branch_zero(asm, 8, "n3_q3_probe_boundary")
    asm.br("n3_q3_long_head")
    asm.nop(2)
    asm.label("n3_q3_probe_boundary")
    # For two 416-sample spans on the same grid, the only untested
    # 64+16 windows start at -64, -48, -32 and -16. A candidate below
    # causes a full search with unchanged L-LTF context.
    _emit_store_state(asm, ST_PROBE, 7)
    asm.mov32_d(JOIN_DMEM + 4 * (HISTORY - 64), 0)
    asm.mov32_d(128, 2)
    asm.br("n3_q3_join_scan")
    asm.nop(2)
    asm.label("n3_q3_long_head")
    asm.mov_a_to_a(6, 5)
    asm.nop(5)
    asm.label("n3_q3_short_head")
    asm.add(4, 6, 2)
    asm.label("n3_q3_join_scan")
    asm.mov32_d(scan.N3_Q3_SCAN_DECODED_DMEM, 1)
    asm.mov32_d(JOIN_SCAN_DMEM, 3)
    asm.nop(5)
    asm.br("n3_q3_scan_from_args")
    asm.nop(2)

    asm.label("n3_q3_window_scan_return")
    _emit_load_state(asm, ST_PROBE, 4)
    _branch_zero(asm, 4, "n3_q3_full_join_result")
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_PROBE, 0)
    asm.mov32_r(scan.N3_Q3_SCAN_ROUGH_DMEM, "r2")
    asm.nop(3)
    asm.ldw(2, 7)
    asm.nop(5)
    _branch_zero(asm, 7, current)
    asm.mov32_d(JOIN_DMEM, 0)
    asm.mov32_d(2 * HISTORY, 2)
    asm.br("n3_q3_join_scan")
    asm.nop(2)
    asm.label("n3_q3_full_join_result")
    asm.mov32_r(JOIN_SCAN_DMEM + 0x30, "r0")
    asm.nop(3)
    asm.ldw(0, 8, post_inc=True)
    asm.ldw(0, 9, post_inc=False)
    asm.nop(5)
    _branch_zero(asm, 9, current)
    _emit_require_full_search(asm, JOIN_SCAN_DMEM, current)
    _emit_load_state(asm, ST_HISTORY, 4)
    asm.sub_imm(8, N3_Q3_FRAME_LTF_OFFSET, 5)
    asm.nop(5)
    asm.sub(5, 4, 5)
    asm.nop(5)
    _branch_negative(asm, 5, "n3_q3_join_found")
    asm.br(current)
    asm.nop(2)

    asm.label("n3_q3_join_found")
    _save_alternate(asm, active=False)
    _latch_orientation(asm)
    _emit_load_state(asm, ST_TMP_COUNT, 6)
    asm.add(4, 6, 6)
    asm.mov32_d(JOIN_DMEM, 5)
    asm.nop(5)
    for offset, reg in ((ST_TMP_SOURCE, 5), (ST_TMP_COUNT, 6), (ST_TMP_EXACT, 8), (ST_TMP_SCORE, 9)):
        _emit_store_state(asm, offset, reg)
    asm.br(accept)
    asm.nop(2)

    asm.label(current)
    _emit_load_state(asm, ST_TMP_SCORE, 4)
    _branch_zero(asm, 4, retain)
    _emit_require_full_search(asm, scan.N3_Q3_SCAN_RESULT_DMEM, retain)
    asm.br(accept)
    asm.nop(2)

    asm.label(retain)
    _emit_load_state(asm, ST_HISTORY, 4)
    _emit_load_state(asm, ST_TMP_SOURCE, 5)
    _emit_load_state(asm, ST_TMP_COUNT, 6)
    _branch_zero(asm, 4, "n3_q3_select_suffix")
    asm.add(4, 6, 6)
    asm.mov32_d(JOIN_DMEM, 5)
    asm.nop(5)
    asm.label("n3_q3_select_suffix")
    asm.mov32_d(HISTORY, 7)
    asm.nop(5)
    asm.label("n3_q3_suffix_limit")
    asm.sub(6, 7, 4)
    asm.nop(5)
    _branch_negative(asm, 4, "n3_q3_save_suffix")
    asm.mov_a_to_a(6, 7)
    asm.shift(4, 2, 4)
    asm.nop(5)
    asm.add(5, 4, 5)
    asm.nop(5)
    asm.br("n3_q3_save_suffix")
    asm.nop(2)

    # A ready frame can end in the middle of the next preamble's block.
    # Keep the entire unused suffix before OP34 reuses the input scratch.
    asm.label("n3_q3_hold_remainder")
    _emit_load_state(asm, ST_NEXT_ADDR, 4)
    _branch_zero(asm, 4, publish)
    _emit_load_state(asm, ST_TMP_SOURCE, 5)
    _emit_load_state(asm, ST_TMP_COUNT, 6)
    _emit_load_state(asm, ST_TMP_COPY, 4)
    _emit_load_state(asm, ST_TMP_SOURCE_START, 7)
    asm.add(4, 7, 4)
    asm.mov32_d(-16, 7)
    asm.nop(5)
    asm.band(7, 4)
    asm.nop(5)
    asm.sub(6, 4, 6)
    asm.shift(4, 2, 4)
    asm.nop(5)
    asm.add(5, 4, 5)
    asm.nop(5)
    # A complete short frame can fit inside the retained suffix. Bound
    # the next join even for a stream of back-to-back minimum-size frames
    # that yields more than one MPDU per OP33 invocation.
    asm.mov32_d(N3_Q3_FRAME_MAX_BLOCK, 7)
    asm.nop(5)
    asm.sub(7, 6, 4)
    asm.nop(5)
    _branch_negative(asm, 4, "n3_q3_suffix_overflow")
    asm.br("n3_q3_save_suffix")
    asm.nop(2)
    asm.label("n3_q3_suffix_overflow")
    _emit_load_state(asm, ST_OVERRUNS, 4)
    asm.add_imm(4, 1, 4)
    asm.nop(5)
    _emit_store_state(asm, ST_OVERRUNS, 4)
    asm.br("n3_q3_select_suffix")
    asm.nop(2)

    asm.label("n3_q3_save_suffix")
    _emit_store_state(asm, ST_HISTORY, 6)
    asm.mov_d_to_r(0, 5)
    asm.mov32_r(JOIN_DMEM, "r1")
    _emit_copy_vectors(asm, "n3_q3_save", 6, spaced=adaptive)
    asm.br(publish)
    asm.nop(2)


def _trace_count(asm: ca.CevaAsm, field: int) -> None:
    """Increment a diagnostic word, clobbering only r2 and a0."""
    offset = TRACE - N3_Q3_WINDOW_STATE_DMEM + field
    _emit_load_state(asm, offset, 0)
    asm.add_imm(0, 1, 0)
    asm.nop(5)
    _emit_store_state(asm, offset, 0)


def _count_length(asm: ca.CevaAsm, target: int, address: int) -> None:
    """Increment one fixed counter if a6 holds target. Preserve a5 and a6."""
    label = f"n3_q3_length_{address}"
    asm.mov32_d(target, 1)
    asm.nop(5)
    asm.sub(6, 1, 0)
    asm.nop(5)
    _branch_zero(asm, 0, label)
    asm.br(label + "_done")
    asm.nop(2)
    asm.label(label)
    _trace_count(asm, address - TRACE)
    asm.label(label + "_done")


def _emit_header_gate(asm: ca.CevaAsm, publish: str) -> None:
    """Classify a contiguous header once, even if a join spans a whole short frame."""
    _emit_load_state(asm, ST_HEADER, 4)
    _branch_zero(asm, 4, "n3_q3_header_needed")
    asm.br("n3_q3_header_known")
    asm.nop(2)
    asm.label("n3_q3_header_needed")
    _emit_load_state(asm, ST_FILLED, 4)
    asm.mov32_d(HEADER_SAMPLES, 5)
    asm.nop(5)
    asm.sub(4, 5, 6)
    asm.nop(5)
    _branch_negative(asm, 6, publish)
    # Shed only unclassified candidates. A skipped header has no
    # distance bin, peak or mirror classification to report.
    from . import resident as rx

    rx.emit_header_admission(asm)
    _trace_count(asm, TR_ATTEMPTS)
    _emit_load_state(asm, ST_MIRROR, 4)
    _branch_zero(asm, 4, "n3_q3_canonical_attempts")
    _trace_count(asm, MIRROR_ATTEMPTS - TRACE)
    asm.label("n3_q3_canonical_attempts")
    asm.br("n3_q3_classify_header")
    asm.nop(2)

    # a5 is a fixed target from the classifier, or zero for unsupported
    # headers. Never feed a failed classification to the LDPC decoder.
    asm.label("n3_q3_header_selected")
    _branch_zero(asm, 5, "n3_q3_header_miss")
    _trace_count(asm, TR_HEADERS)
    _count_length(asm, 116, HT_116)
    _count_length(asm, 1271, HT_LONG)
    _emit_load_state(asm, ST_MIRROR, 4)
    _branch_zero(asm, 4, "n3_q3_canonical_headers")
    _trace_count(asm, MIRROR_HEADERS - TRACE)
    asm.label("n3_q3_canonical_headers")
    _emit_store_state(asm, ST_TARGET, 5)
    _emit_store_state(asm, ST_HEADER, 6)
    _emit_load_state(asm, ST_FILLED, 4)
    asm.sub(4, 5, 6)
    asm.nop(5)
    _branch_negative(asm, 6, publish)
    # This block already contained the end. Retain the unused suffix,
    # including the first samples of a following preamble.
    _emit_load_state(asm, ST_TMP_COPY, 7)
    asm.sub(7, 6, 7)
    asm.nop(5)
    _emit_store_state(asm, ST_TMP_COPY, 7)
    _emit_store_state(asm, ST_FILLED, 5)
    asm.br("n3_q3_header_known")
    asm.nop(2)

    asm.label("n3_q3_header_miss")
    _emit_load_state(asm, ST_FILLED, 10)
    for offset in (ST_ACTIVE, ST_FILLED, ST_TMP_COPY, ST_TMP_SOURCE_START):
        _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + offset, 0)
    # A strong unrelated boundary preamble can hide a later valid
    # HT frame. Try the already-scanned public candidate once, with
    # its original orientation and the normal full-search guard.
    _emit_load_state(asm, ALT_SCORE, 4)
    _branch_zero(asm, 4, "n3_q3_no_alternate")
    for i, field in enumerate(ALTERNATE):
        _emit_load_state(asm, ST_BYTES + 4 * i, 5)
        _emit_store_state(asm, field, 5)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ALT_SCORE, 0)
    asm.br("n3_q3_use_current")
    asm.nop(2)
    asm.label("n3_q3_no_alternate")
    # An unrelated packet may precede the first few STF samples of the
    # target at the end of this very block. Keep that suffix for OP32.
    _emit_load_state(asm, ST_NEXT_ADDR, 4)
    _branch_zero(asm, 4, publish)
    # A valid L-STF can occur anywhere after a rejected header.
    # Keep that unclassified suffix on the original 16-sample grid.
    # The alternate path above has already been tried or is empty.
    asm.mov32_d(HEADER_SAMPLES - 15, 7)
    asm.mov32_d(-16, 6)
    asm.nop(5)
    asm.sub(10, 7, 7)
    asm.nop(5)
    asm.band(6, 7)
    asm.nop(5)
    asm.mov32_d(HISTORY, 6)
    asm.nop(5)
    asm.sub(7, 6, 4)
    asm.nop(5)
    _branch_negative(asm, 4, "n3_q3_retain")
    asm.mov32_d(N3_Q3_FRAME_MAX_BLOCK, 6)
    asm.nop(5)
    asm.sub(6, 7, 4)
    asm.nop(5)
    _branch_negative(asm, 4, "n3_q3_cap_miss")
    asm.br("n3_q3_miss_suffix")
    asm.nop(2)
    asm.label("n3_q3_cap_miss")
    asm.mov_a_to_a(7, 6)
    asm.label("n3_q3_miss_suffix")
    _emit_load_state(asm, ST_TMP_SOURCE, 5)
    _emit_load_state(asm, ST_TMP_COUNT, 6)
    asm.br("n3_q3_suffix_limit")
    asm.nop(2)
    asm.br("n3_q3_retain")
    asm.nop(2)
    asm.label("n3_q3_header_known")


def _emit_window_step(asm: ca.CevaAsm, adaptive: bool) -> None:
    """Advance one OP31/OP32 block through idle, active, or ready state."""
    body = "n3_q3_window_step_body"
    idle = "n3_q3_window_idle"
    start_frame = "n3_q3_window_start"
    append_active = "n3_q3_window_append_active"
    after_append = "n3_q3_window_after_append"
    reject = "n3_q3_window_err_range"
    err_exact = "n3_q3_window_err_exact"
    err_tail = "n3_q3_window_err_tail"
    complete = "n3_q3_window_complete"
    publish = "n3_q3_window_publish"

    # Reset stale DMEM automatically on the first real block.  The reset leaf
    # only writes a0/r0/r2, preserving this command's a1..a4 arguments.  a14
    # temporarily preserves exact_score across the magic probe.
    asm.mov_a_to_a(14, 4)
    _emit_load_state(asm, ST_MAGIC, 4)
    asm.mov32_d(STATE_MAGIC, 5)
    asm.nop(5)
    asm.sub(4, 5, 4)
    asm.nop(5)
    asm.mov_d_to_r(6, 4)
    asm.nop(4)
    asm.cmpzs(6, "prs0")
    asm.nop(2)
    asm.br("n3_q3_window_step_restore", cc="prs0")
    asm.nop(2)
    asm.call_label("sub_n3_q3_window_reset")
    asm.nop(2)
    asm.label("n3_q3_window_step_restore")
    asm.mov_a_to_a(4, 14)
    asm.nop(5)

    asm.label(body)

    # Persist the RPC arguments before the packing leaf can reuse accumulators.
    # a1=source block, a2=count, a3=exact start, a4=exact score.
    _emit_store_state(asm, ST_TMP_SOURCE, 1)
    _emit_store_state(asm, ST_TMP_COUNT, 2)
    _emit_store_state(asm, ST_TMP_EXACT, 3)
    _emit_store_state(asm, ST_TMP_SCORE, 4)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ALT_SCORE, 0)

    # Before any append or join, bound the input to one half of JOIN_DMEM.
    _branch_zero(asm, 2, reject)
    _branch_negative(asm, 2, reject)
    asm.mov32_d(N3_Q3_FRAME_MAX_BLOCK, 5)
    asm.nop(5)
    asm.sub(5, 2, 5)
    asm.nop(5)
    _branch_negative(asm, 5, reject)

    # Increment and publish block count.
    _emit_load_state(asm, ST_BLOCK_COUNT, 4)
    asm.add_imm(4, 1, 4)
    asm.nop(5)
    _emit_store_state(asm, ST_BLOCK_COUNT, 4)

    _emit_load_state(asm, ST_READY, 4)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3_q3_window_not_ready", cc="pr0")
    asm.nop(2)
    asm.br("n3_q3_window_busy")
    asm.nop(2)
    asm.label("n3_q3_window_not_ready")
    _emit_continuity(asm)
    _emit_load_state(asm, ST_ACTIVE, 4)
    _branch_zero(asm, 4, idle)
    _emit_load_state(asm, ST_TMP_SCORE, 5)
    _branch_zero(asm, 5, "n3_q3_no_second_candidate")
    _save_alternate(asm, active=True)
    asm.label("n3_q3_no_second_candidate")

    # A sample block is in progress: copy from the start of this block.
    asm.mov32_d(0, 4)
    _emit_store_state(asm, ST_TMP_SOURCE_START, 4)
    _emit_load_state(asm, ST_FILLED, 4)
    _emit_load_state(asm, ST_TARGET, 5)
    asm.sub(5, 4, 5)  # remaining samples
    _emit_load_state(asm, ST_TMP_COUNT, 4)
    asm.sub(4, 5, 6)
    asm.nop(5)
    asm.mov_d_to_r(8, 6)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(append_active, cc="prs0")
    asm.nop(2)
    asm.mov_a_to_a(4, 5)
    asm.label(append_active)
    _emit_store_state(asm, ST_TMP_COPY, 4)
    _emit_load_state(asm, ST_TMP_SOURCE, 0)
    asm.mov_a_to_a(1, 4)
    asm.nop(5)
    asm.call_label("sub_n3_q3_window_append")
    asm.nop(2)
    asm.br(after_append)
    asm.nop(2)

    asm.label(idle)
    _emit_join(asm, "n3_q3_accept_candidate", publish, adaptive)
    asm.label("n3_q3_accept_candidate")
    # exact_start == 0xffffffff or exact_score == 0 means no new frame.
    _emit_load_state(asm, ST_TMP_EXACT, 4)
    asm.mov32_d(0xFFFFFFFF, 5)
    asm.nop(5)
    asm.sub(4, 5, 4)
    asm.nop(5)
    asm.mov_d_to_r(6, 4)
    asm.nop(4)
    asm.cmpzs(6, "prs0")
    asm.nop(2)
    asm.br(publish, cc="prs0")
    asm.nop(2)
    _emit_load_state(asm, ST_TMP_SCORE, 4)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br(publish, cc="pr0")
    asm.nop(2)

    # Validate exact_start >= 192 and exact_start < block sample count.
    _emit_load_state(asm, ST_TMP_EXACT, 4)
    asm.sub_imm(4, N3_Q3_FRAME_LTF_OFFSET, 5)  # start = exact - 192
    asm.nop(5)
    asm.mov_d_to_r(8, 5)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(err_exact, cc="prs0")
    asm.nop(2)
    _emit_load_state(asm, ST_TMP_COUNT, 6)
    asm.sub(5, 6, 7)
    asm.nop(5)
    asm.mov_d_to_r(8, 7)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(start_frame, cc="prs0")
    asm.nop(2)
    asm.br(reject)
    asm.nop(2)

    asm.label(start_frame)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_QUIET, 0)
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_HISTORY, 0)
    _emit_store_state(asm, ST_TMP_SOURCE_START, 5)
    _emit_load_state(asm, ST_EXACT_COUNT, 6)
    asm.add_imm(6, 1, 6)
    asm.nop(5)
    _emit_store_state(asm, ST_EXACT_COUNT, 6)
    _emit_store_state(asm, ST_LAST_EXACT_START, 4)
    _emit_load_state(asm, ST_TMP_SCORE, 6)
    _emit_store_state(asm, ST_LAST_EXACT_SCORE, 6)
    base = TRACE - N3_Q3_WINDOW_STATE_DMEM
    _trace_count(asm, TR_EXACT)
    _emit_store_state(asm, base + TR_START, 4)
    _emit_store_state(asm, base + TR_SCORE, 6)
    _emit_load_state(asm, base + TR_PEAK, 0)
    asm.sub(6, 0, 0)
    asm.nop(5)
    _branch_negative(asm, 0, "n3_q3_keep_peak")
    _emit_store_state(asm, base + TR_PEAK, 6)
    asm.label("n3_q3_keep_peak")

    asm.mov32_d(1, 6)
    asm.mov32_d(0, 4)
    _emit_store_state(asm, ST_READY, 4)
    _emit_store_state(asm, ST_ACTIVE, 6)
    _emit_store_state(asm, ST_FILLED, 4)
    _emit_store_state(asm, ST_TAIL_COUNT, 4)

    # copy = min(block_count - start, target), source = block + start*4.
    _emit_load_state(asm, ST_TMP_COUNT, 6)
    asm.sub(6, 5, 6)  # remaining block samples
    asm.nop(5)
    asm.mov32_d(N3_Q3_FRAME_SAMPLES, 7)
    asm.nop(5)
    asm.sub(6, 7, 8)
    asm.nop(5)
    asm.mov_d_to_r(8, 8)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br("n3_q3_window_copy_ready", cc="prs0")
    asm.nop(2)
    asm.mov_a_to_a(6, 7)
    asm.label("n3_q3_window_copy_ready")
    _emit_store_state(asm, ST_TMP_COPY, 6)
    _emit_load_state(asm, ST_TMP_SOURCE, 0)
    asm.shift(5, 2, 5, logical=True)
    asm.nop(5)
    asm.add(0, 5, 0)
    asm.nop(5)
    asm.mov_a_to_a(1, 6)
    asm.nop(5)
    asm.call_label("sub_n3_q3_window_append")
    asm.nop(2)

    asm.label(after_append)
    _emit_header_gate(asm, publish)
    _emit_load_state(asm, ST_FILLED, 4)
    _emit_load_state(asm, ST_TARGET, 5)
    asm.sub(4, 5, 6)
    asm.nop(5)
    asm.mov_d_to_r(8, 6)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(publish, cc="prs0")
    asm.nop(2)

    # A sample block without room for more samples must close at exactly the
    # expected target.  Otherwise raise a sticky state error in ready=0x80.
    asm.sub(4, 5, 6)
    asm.nop(5)
    asm.mov_d_to_r(6, 6)
    asm.nop(4)
    asm.cmpzs(6, "prs0")
    asm.nop(2)
    asm.br(complete, cc="prs0")
    asm.nop(2)
    asm.mov32_d(0x80, 4)
    _emit_store_state(asm, ST_READY, 4)
    asm.br(publish)
    asm.nop(2)

    asm.label(complete)
    _emit_load_state(asm, ST_TAIL_COUNT, 4)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3_q3_window_complete_ok", cc="pr0")
    asm.nop(2)
    asm.br(err_tail)
    asm.nop(2)
    asm.label("n3_q3_window_complete_ok")
    asm.nop(2)
    _emit_load_state(asm, ST_SEQUENCE, 4)
    asm.add_imm(4, 1, 4)
    asm.nop(5)
    _emit_store_state(asm, ST_SEQUENCE, 4)
    asm.mov32_d(1, 4)
    _emit_store_state(asm, ST_READY, 4)
    asm.nop(4)
    asm.mov32_d(0, 4)
    _emit_store_state(asm, ST_ACTIVE, 4)
    asm.br("n3_q3_hold_remainder")
    asm.nop(2)

    asm.label("n3_q3_window_busy")
    # A second exact hit before CP consumes the ready window is counted, but
    # never overwrites the complete frame.
    _emit_load_state(asm, ST_TMP_EXACT, 4)
    asm.mov32_d(0xFFFFFFFF, 5)
    asm.nop(5)
    asm.sub(4, 5, 4)
    asm.nop(5)
    asm.mov_d_to_r(6, 4)
    asm.nop(4)
    asm.cmpzs(6, "prs0")
    asm.nop(2)
    asm.br(publish, cc="prs0")
    asm.nop(2)
    _emit_load_state(asm, ST_TMP_SCORE, 4)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br(publish, cc="pr0")
    asm.nop(2)
    _emit_load_state(asm, ST_OVERRUNS, 4)
    asm.add_imm(4, 1, 4)
    asm.nop(5)
    _emit_store_state(asm, ST_OVERRUNS, 4)
    asm.br(publish)
    asm.nop(2)

    asm.label(err_exact)
    asm.mov32_d(0x82, 4)
    asm.br("n3_q3_window_store_error")
    asm.nop(2)

    asm.label(reject)
    asm.mov32_d(0x83, 4)
    asm.br("n3_q3_window_store_error")
    asm.nop(2)

    asm.label(err_tail)
    asm.mov32_d(0x84, 4)
    asm.label("n3_q3_window_store_error")
    _emit_store_state(asm, ST_READY, 4)
    asm.br(publish)
    asm.nop(2)


def emit_q3_window_handler(asm: ca.CevaAsm, *, adaptive: bool = False, retry_current: bool = False) -> None:
    """Emit OP33 with its scalar packing leaves and state machine."""
    _emit_append(asm, adaptive, stock_tile=retry_current)
    _emit_init(asm)
    _emit_publish(asm)

    asm.label("do_n3_q3_window")
    asm.mov32_r(RPC_MBOX_A0_ADDR, "r4")
    asm.nop(2)
    asm.ldw(4, 0, post_inc=True)
    asm.ldw(4, 1, post_inc=True)
    asm.ldw(4, 2, post_inc=True)
    asm.ldw(4, 3, post_inc=True)
    asm.ldw(4, 4, post_inc=False)
    asm.nop(5)

    asm.cmp_eq_imm4(0, 2, pr=0)
    asm.nop(2)
    asm.br("n3_q3_window_rearm", cc="pr0")
    asm.nop(2)
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br("n3_q3_window_init_only", cc="pr0")
    asm.nop(2)
    # The address comparison alone cannot see a complete ring revolution.
    # Invalidate the expected address, preserving block and sequence counters.
    asm.cmp_eq_imm4(0, ADVANCE_AFTER_GAP, pr=0)
    asm.nop(2)
    asm.br("n3_q3_window_gap", cc="pr0")
    asm.nop(2)
    asm.cmp_eq_imm4(0, 1, pr=0)
    asm.nop(2)
    asm.br("n3_q3_window_advance", cc="pr0")
    asm.nop(2)
    asm.br("n3_q3_window_err_range")
    asm.nop(2)
    asm.label("n3_q3_window_gap")
    _emit_store_const(asm, N3_Q3_WINDOW_STATE_DMEM + ST_NEXT_ADDR, 0)
    asm.label("n3_q3_window_advance")
    _emit_window_step(asm, adaptive)

    asm.label("n3_q3_window_init_only")
    _emit_store_const(asm, ingest.N3_Q3_INPUT_ADDR_DMEM, 0)
    asm.call_label("sub_n3_q3_window_reset")
    asm.nop(2)
    asm.br("n3_q3_window_done")
    asm.nop(2)

    asm.label("n3_q3_window_rearm")
    _emit_rearm(asm)
    asm.br("n3_q3_window_publish")
    asm.nop(2)

    asm.label("n3_q3_window_done")
    asm.mov32_d(0, 0)
    asm.br("cmd_done")
    asm.nop(2)
