# SPDX-License-Identifier: GPL-3.0-or-later
"""Classify the Wi-Fi header before scheduling payload processing."""

from __future__ import annotations

import ceva_asm as ca

from . import carrier, layout, scan, soft, window
from . import fft as fft64
from .profiles import (
    HEADER_FIRST_LENGTHS,
    HEADER_LAST_LENGTHS,
    HEADER_MASKS,
    HEADER_MAX_ERRORS,
    HEADER_SAMPLES,
    HEADER_TABLE,
    HEADER_VECTORS,
    MAX_LENGTH,
    MIN_LENGTH,
    PROFILE_TABLE,
    PROFILES,
    header_delta,
)


def _emit_sum16(asm: ca.CevaAsm, address: int) -> None:
    """Reduce 16 native words into a0, clobbering all accumulators."""
    asm.mov32_r(address, "r0")
    asm.nop(4)
    for reg in range(0, 16, 2):
        asm.ld2dw(0, reg, mode="inc")
    asm.nop(5)
    for step in (1, 2, 4, 8):
        for reg in range(0, 16, step * 2):
            asm.add(reg, reg + step, reg)
        asm.nop(5)


# Score is ordered first by Hamming distance, then by packet length.
# The 11 low bits cover 56..1271. All metrics and differences fit int32.
LENGTH_BITS = 11
assert MAX_LENGTH < 1 << LENGTH_BITS


def _emit_header_match(asm: ca.CevaAsm, variant: int, *, full_size_first: bool = False) -> None:
    """Find the closest of 16 codewords per group and retain one best per lane.

    A distance below eight allows at most one length across both variants.
    With no match, expose only the distance for selecting a diagnostic.
    """
    end = f"n3sig_match_end_{variant}"
    if not variant:
        window.ingest._set_vconst(asm, 97 << LENGTH_BITS, "vo3")
    for i, delta in enumerate(header_delta()):
        layout.load_word(asm, layout.HEADER_SIGNS + i * 4, 0)
        if variant and delta:
            asm.mov32_d(delta, 1)
            asm.nop(5)
            asm.bxor(1, 0)
            asm.nop(5)
        asm.vmova_a0_vc0()
        asm.nop(4)
        asm.vfill(0, 8 + i)

    # vi0..3 are the partial counts, vi4..7 scratch and vi8..11 observed bits.
    # vo0..2 are the SWAR masks, vo3 the best metrics from both flag variants.
    # Most OpenIPC frames use length 1271 with not-sounding set. Try
    # that vector first. The codebook's minimum distance is 16, so a
    # match within seven errors is unique across both flag variants.
    groups = len(PROFILES) // 16
    assert groups > 1 and groups * 16 == len(PROFILES)
    if full_size_first:
        assert variant == 0
        asm.mov32_d(1, 6)  # first pass, still owe the other groups on a miss
    asm.mov32_r(HEADER_MASKS - 4 * 64 if full_size_first else HEADER_TABLE, "r0")
    asm.mov32_r(HEADER_VECTORS, "r1")
    asm.mov32_r(HEADER_VECTORS + 3 * 64, "r2")
    asm.mov32_r(HEADER_VECTORS + 5 * 64, "r3")
    asm.mov32_r(HEADER_LAST_LENGTHS if full_size_first else HEADER_FIRST_LENGTHS, "r4")
    asm.mov32_r(layout.HEADER_SUM, "r5")
    asm.mov32_r(64, "s0")
    asm.vmovi(-1, 0)
    asm.vmovi(-2, 1)
    asm.vmovi(-4, 2)
    asm.mov32_d(0 if full_size_first else groups - 1, 0)
    asm.vlddw(1, "vo0", mode="s0")
    asm.vlddw(1, "vo1", mode="s0")
    asm.vlddw(1, "vo2", mode="s0")
    if full_size_first:
        asm.label("n3sig_scan_lengths")
    asm.vlddw(4, 6)
    asm.nop(3)
    asm.vstdw(6, 5)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep(end)
    for i in range(4):
        asm.vlddw(0, i, mode="s0")
    for i in range(4):
        asm.vxor(i, 8 + i, i)
    for i in range(4):
        asm.vshift(i, 0, 4 + i, logical=True)
    for i in range(4):
        asm.vand(4 + i, "vo0", 4 + i)
    for i in range(4):
        asm.vsub32(i, 4 + i, i)
    for i in range(4):
        asm.vshift(i, 1, 4 + i, logical=True)
    for i in range(4):
        asm.vand(i, "vo1", i)
    for i in range(4):
        asm.vand(4 + i, "vo1", 4 + i)
    for i in range(4):
        asm.vadd32(i, 4 + i, i)
    for i in range(4):
        asm.vshift(i, 2, 4 + i, logical=True)
    for i in range(4):
        asm.vadd32(i, 4 + i, i)
    for i in range(4):
        asm.vand(i, "vo2", i)
    # Four byte counts sum to at most 96. Add the four bytes and keep
    # the low byte before forming a scalar key for each lane.
    asm.vmovi(-8, 3)
    asm.vadd32(0, 1, 0)
    asm.vadd32(2, 3, 2)
    asm.vlddw(2, 3)
    asm.vlddw(3, 5)
    asm.vadd32(0, 2, 0)
    asm.vlddw(5, 4)
    asm.nop(1)
    asm.vshift(0, 3, 1, logical=True)
    asm.vmovi(-16, 3)
    asm.nop(1)
    asm.vadd32(0, 1, 0)
    asm.nop(2)
    asm.vshift(0, 3, 1, logical=True)
    asm.vmovi(LENGTH_BITS, 3)
    asm.nop(1)
    asm.vadd32(0, 1, 0)
    asm.vadd32(4, 5, 5)
    asm.nop(1)
    asm.vand(0, 3, 0)
    asm.nop(2)
    asm.vshift(0, 3, 0)
    asm.vmovi(-31, 3)
    asm.vstdw(5, 5)
    asm.vadd32(0, 4, 0)
    asm.nop(2)
    asm.vsub32(0, "vo3", 0)
    asm.nop(2)
    asm.vshift(0, 3, 1)
    asm.nop(2)
    asm.vand(0, 1, 0)
    asm.nop(2)
    asm.label(end)
    asm.vadd32("vo3", 0, "vo3")
    asm.nop(4)

    # Pairwise horizontal minimum. Each shifted load stays in the 256-byte
    # sum scratch. Do not disturb vo3 if the other variant is still needed.
    asm.mov32_r(layout.HEADER_SUM, "r0")
    asm.nop(4)
    asm.vstdw("vo3", 0)
    for stride in (32, 16, 8, 4):
        asm.mov32_r(layout.HEADER_SUM + stride, "r1")
        asm.nop(4)
        asm.vlddw(0, 0)
        asm.vlddw(1, 1)
        asm.nop(2)
        asm.vsub32(1, 0, 1)
        asm.nop(2)
        asm.vshift(1, 3, 2)
        asm.nop(2)
        asm.vand(1, 2, 1)
        asm.nop(2)
        asm.vadd32(0, 1, 0)
        asm.nop(3)
        asm.vstdw(0, 0)
    asm.nop(5)
    asm.ldw(0, 0, post_inc=False)
    asm.nop(5)
    asm.shift(0, -LENGTH_BITS, 7, logical=True)
    asm.nop(5)
    asm.sub_imm(7, HEADER_MAX_ERRORS + 1, 1)
    asm.nop(5)
    window._branch_negative(asm, 1, "n3sig_check_length")
    if full_size_first:
        # The horizontal reduction left the per-lane best keys in vo3.
        # Keep those keys (including the length tie-break) and reuse the
        # same kernel for all but the last group. LCI counts repeats.
        window._branch_zero(asm, 6, "n3sig_next_flag")
        asm.mov32_d(0, 6)
        asm.mov32_r(HEADER_TABLE, "r0")
        asm.mov32_r(HEADER_FIRST_LENGTHS, "r4")
        asm.mov32_d(groups - 2, 0)
        asm.br("n3sig_scan_lengths")
        asm.nop(2)
        asm.label("n3sig_next_flag")


def _emit_classify_signs(asm: ca.CevaAsm, *, full_size_first: bool = False) -> None:
    """Return accepted length in a6, nearest distance/length in a7 and a8."""
    _emit_header_match(asm, 0, full_size_first=full_size_first)
    _emit_header_match(asm, 1)
    # Both variants exceeded the threshold. Preserve the nearest length
    # in a8 for the diagnostic only. a6 is the only admission result.
    asm.mov32_d(0, 6)
    asm.br("n3sig_keep_nearest")
    asm.nop(2)
    asm.label("n3sig_check_length")
    asm.mov32_d((1 << LENGTH_BITS) - 1, 1)
    asm.nop(5)
    asm.band(1, 0)
    asm.nop(5)
    asm.mov_a_to_a(6, 0)
    asm.label("n3sig_keep_nearest")
    asm.mov32_d((1 << LENGTH_BITS) - 1, 8)
    asm.nop(5)
    asm.band(0, 8)
    asm.nop(5)


def emit_profile_address(asm: ca.CevaAsm, length: int, fail: str) -> None:
    """Bound the table index before using it to form an r0 address."""
    asm.mov32_d(MIN_LENGTH, 2)
    asm.mov32_d(MAX_LENGTH, 3)
    asm.nop(5)
    asm.sub(length, 2, 2)
    asm.sub(3, length, 3)
    asm.nop(5)
    window._branch_negative(asm, 2, fail)
    window._branch_negative(asm, 3, fail)
    asm.shift(2, 3, 2, logical=True)
    asm.mov32_d(PROFILE_TABLE, 3)
    asm.nop(5)
    asm.add(2, 3, 2)
    asm.nop(5)
    asm.mov_d_to_r(0, 2)
    asm.nop(4)


def emit_signal_stats(asm: ca.CevaAsm, *, training: bool, scratch: int = layout.HEADER_SUM) -> None:
    """Summarize magnitudes without copying payload bits out of OP34.

    Use the first 192 unpacked training samples before the CFO rotation,
    or the first 208 LLRs (two HT20 symbols) after the matched filter.
    Both reductions fit a 16-bit lane, including int16 full-scale input
    rounded to the higher precision path (192 * 256 < 65536).
    """
    if training:
        label, address, rows = "n3sig_train", layout.HEADER_IQ, 12
        result = window.SIG_ABS
        add, sub, shift = asm.vadd16, asm.vsub16, asm.vshiftw
        threshold, sign = 0x000F000F, -15
    else:
        label, address, rows = "n3phy_llr", layout.N3_PHY_SOFT_DMEM, 13
        result = layout.LLR_METRICS
        add, sub, shift = asm.vadd32, asm.vsub32, asm.vshift
        threshold, sign = 23, -31
    asm.mov32_r(address, "r0")
    asm.mov32_r(64, "s0")
    window.ingest._set_vconst(asm, threshold, "vi2")
    asm.vmovi(sign, 0)
    asm.mov32_d(rows - 1, 2)
    asm.vxor(4, 4, 4)
    asm.vxor(5, 5, 5)
    asm.vxor(6, 6, 6)
    asm.vxor(7, 7, 7)
    asm.nop(3)
    asm.mov_lci0(2)
    asm.nop(3)
    asm.bkrep(label + "_end")
    asm.vlddw(0, 0, mode="s0")
    asm.nop(2)
    shift(0, 0, 1)
    asm.nop(2)
    asm.vxor(0, 1, 0)
    asm.nop(2)
    sub(0, 1, 0)  # abs(x)
    asm.nop(2)
    sub(2, 0, 1)  # negative if abs(x) reaches the threshold
    sub(7, 0, 3)
    add(4, 0, 4)
    shift(1, 0, 1)
    shift(3, 0, 3)
    asm.nop(2)
    sub(6, 3, 6)  # nonzero count
    asm.label(label + "_end")
    sub(5, 1, 5)
    asm.nop(2)
    asm.mov32_r(scratch, "r0")
    asm.nop(4)
    regs = (4, 5) if training else (4, 5, 6)
    for reg in regs:
        asm.vstdw(reg, 0, mode="s0")
    asm.nop(4)
    for i in range(len(regs)):
        _emit_sum16(asm, scratch + i * 64)
        asm.mov32_r(result + 4 * i, "r1")
        asm.nop(4)
        asm.stw(0, 1, post_inc=False)


def _emit_distance_histogram(asm: ca.CevaAsm) -> None:
    """Count completed attempts in bins of four errors, saturated at 56+."""
    asm.shift(7, -2, 0, logical=True)
    asm.sub_imm(7, 56, 1)
    asm.nop(5)
    window._branch_negative(asm, 1, "n3sig_bin")
    asm.mov32_d(14, 0)
    asm.nop(5)
    asm.label("n3sig_bin")
    asm.shift(0, 2, 0)
    asm.mov32_d(window.SIG_HIST, 1)
    asm.nop(5)
    asm.add(1, 0, 0)
    asm.nop(5)
    asm.mov_d_to_r(1, 0)
    asm.nop(4)
    asm.ldw(1, 0, post_inc=False)
    asm.nop(5)
    asm.add_imm(0, 1, 0)
    asm.nop(5)
    asm.stw(0, 1, post_inc=False)


def emit_trace_fields(asm: ca.CevaAsm, out: int, fields: tuple[int, ...]) -> None:
    asm.mov32_r(out, "r1")
    for addr in fields:
        layout.load_word(asm, addr, 4)
        asm.stw(4, 1, post_inc=True)


def emit_products(asm: ca.CevaAsm, address: int) -> None:
    """Store full-scale relative HT-SIG spectra in natural frequency order."""
    asm.mov32_r(address, "r3")
    asm.mov32_r(layout.HEADER_FFT + 512, "r2")
    asm.mov32_r(64, "s0")
    asm.vlbf(5, "vps0")  # >> 12
    asm.vlbf(3, "vmsn0")
    for _ in range(2):
        asm.mov32_r(layout.HEADER_FFT, "r0")
        asm.mov32_r(layout.HEADER_FFT + 256, "r1")
        asm.nop(4)
        for _ in range(4):
            asm.vlddw(0, 0, mode="s0")
            asm.vlddw(1, 1, mode="s0")
            asm.vlddw(2, 2, mode="s0")
            asm.nop(2)
            asm.vadd16(0, 1, 3)
            asm.nop(3)
            asm.vmpyxp_conj(2, 3, 4)
            asm.nop(5)
            asm.vstdw(4, 3, mode="s0")
    asm.vlbf(1, "vps0")
    asm.nop(4)


def _emit_soft_fallback(asm: ca.CevaAsm) -> None:
    """Try the confidence-weighted decoder only between 8 and 23 hard errors."""
    asm.sub_imm(7, soft.MAX_ERRORS + 1, 0)
    asm.nop(5)
    window._branch_negative(asm, 0, "n3sig_soft_possible")
    asm.br("n3sig_soft_exit")
    asm.nop(2)
    asm.label("n3sig_soft_possible")
    window._branch_zero(asm, 6, "n3sig_soft_start")
    asm.br("n3sig_soft_exit")
    asm.nop(2)
    asm.label("n3sig_soft_start")
    asm.mov32_r(soft.HARD, "r1")
    asm.nop(4)
    asm.stw(7, 1, post_inc=True)
    asm.stw(8, 1, post_inc=False)
    emit_products(asm, soft.PRODUCTS)
    asm.call_label("sub_n3sig_soft_match")
    asm.nop(2)
    layout.load_word(asm, soft.HARD, 7)
    layout.load_word(asm, soft.HARD + 4, 8)
    window._branch_zero(asm, 6, "n3sig_soft_exit")
    # Keep the original nearest distance but expose the selected length.
    asm.mov_a_to_a(8, 6)
    window._trace_count(asm, window.SIG_SOFT - window.TRACE)
    asm.label("n3sig_soft_exit")
    asm.nop(2)


def _emit_header_peaks(asm: ca.CevaAsm) -> None:
    """Keep the strongest observation per attempt modulo four.

    Read the same score carried across a fragmented header. Retain just
    timing, coarse/final CFO, masked signs and one relative HT-SIG spectrum.
    Preserve a6, which still holds the classifier result.
    """
    _emit_distance_histogram(asm)
    assert window.PEAK_COUNT == 2
    done = "n3sig_peak_done"
    layout.load_word(asm, window.TRACE + window.TR_ATTEMPTS, 0)
    asm.mov32_d(window.PEAK_COUNT - 1, 1)
    asm.mov32_d(window.PEAKS, 3)
    asm.nop(5)
    asm.band(1, 0)
    asm.nop(5)
    asm.shift(0, 5, 0)
    asm.nop(5)
    asm.add(3, 0, 0)
    asm.nop(5)
    asm.mov_d_to_r(1, 0)
    layout.load_word(asm, window.TRACE + window.TR_SCORE, 4)
    asm.ldw(1, 5, post_inc=False)
    asm.nop(5)
    asm.sub(4, 5, 0)
    asm.nop(5)
    window._branch_negative(asm, 0, "n3sig_select_trace")
    asm.stw(4, 1, post_inc=True)
    for addr in (
        window.TRACE + window.TR_START,
        layout.HEADER_STATE + layout.ST_CFO_COARSE,
        layout.HEADER_STATE + layout.ST_CFO_Q29,
        *(layout.HEADER_SIGNS + 4 * i for i in range(4)),
    ):
        layout.load_word(asm, addr, 4)
        asm.stw(4, 1, post_inc=True)
    # Prefer the most recent classified frame to a stronger non-HT packet.
    # Until then minimize hard distance, then maximize L-LTF score. Compute
    # the products from the four FFTs without the classifier's input shifts.
    asm.label("n3sig_select_trace")
    window._branch_zero(asm, 6, "n3sig_trace_miss")
    asm.br("n3sig_trace_save")
    asm.nop(2)
    asm.label("n3sig_trace_miss")
    layout.load_word(asm, window.TRACE + window.TR_HEADERS, 5)
    window._branch_zero(asm, 5, "n3sig_trace_search")
    asm.br(done)
    asm.nop(2)
    asm.label("n3sig_trace_search")
    layout.load_word(asm, window.SIG_ATTEMPT, 5)
    window._branch_zero(asm, 5, "n3sig_trace_save")
    layout.load_word(asm, window.SIG_DISTANCE, 5)
    asm.sub(5, 7, 0)
    asm.sub(7, 5, 2)
    asm.nop(5)
    window._branch_negative(asm, 0, done)
    window._branch_negative(asm, 2, "n3sig_trace_save")
    layout.load_word(asm, window.TRACE + window.TR_SCORE, 4)
    layout.load_word(asm, window.SIG_SCORE, 5)
    asm.sub(4, 5, 0)
    asm.nop(5)
    window._branch_negative(asm, 0, done)
    asm.label("n3sig_trace_save")
    asm.mov32_r(window.SIG_DISTANCE, "r1")
    asm.nop(4)
    asm.stw(7, 1, post_inc=True)
    asm.stw(8, 1, post_inc=True)
    emit_trace_fields(
        asm,
        window.SIG_DISTANCE + 8,
        (
            layout.HEADER_STATE + layout.ST_CFO_Q29,
            layout.HEADER_STATE + layout.ST_CFO_COARSE,
            window.TRACE + window.TR_START,
            window.N3_Q3_WINDOW_STATE_DMEM + window.ST_MIRROR,
        ),
    )
    emit_signal_stats(asm, training=True)
    layout.load_word(asm, window.TRACE + window.TR_LENGTH, 6)
    layout.load_word(asm, window.TRACE + window.TR_SCORE, 4)
    layout.load_word(asm, window.TRACE + window.TR_ATTEMPTS, 5)
    asm.mov32_r(window.SIG_SCORE, "r3")
    asm.nop(4)
    asm.stw(4, 3, post_inc=True)
    asm.stw(5, 3, post_inc=False)
    emit_products(asm, window.SIG_PRODUCTS)
    asm.label(done)


def emit_header_classifier(
    asm: ca.CevaAsm, *, backlog_addr: int | None = None, full_size_first: bool = False
) -> None:
    """Match both HT-SIG symbols to a bounded set of CRC-bearing codewords.

    The selector supports the two observed MCS1/STBC1/LDPC1 flag variants.
    It has no general-purpose HT-SIG Viterbi decoder.
    The A55 still checks LDPC convergence, the FCS and the WFB channel.
    """
    resident = backlog_addr is not None
    # The scan always sees raw codes. Apply the selected orientation
    # only while unpacking the signalled header and the OP34 snapshot.
    asm.label("sub_n3_q3_decode_frame")
    asm.ldw(0, 5, post_inc=False)
    window._emit_load_state(asm, window.ST_MIRROR, 4)
    asm.mov_d_to_r(8, 5)
    asm.nop(4)
    from . import mrc

    asm.tsts_bit(0, mrc.MRC_BIT)
    asm.nop(3)
    asm.br("mrc_header", cc="prs0")
    asm.nop(2)
    asm.tsts_bit(0, window.ingest.N3_Q3_DETAIL_BIT)
    asm.nop(3)
    asm.br("n3_q3_detail_check", cc="prs0")
    asm.nop(2)
    asm.label("n3_q3_legacy_unpack")
    window._branch_zero(asm, 4, "sub_n3_q3_decode")
    asm.br("sub_n3_q3_decode_conjugate")
    asm.nop(2)
    asm.label("n3_q3_detail_check")
    window._emit_load_state(asm, window.ST_LAST_EXACT_SCORE, 5)
    asm.mov32_d(layout.DETAIL_MIN_SCORE, 0)
    asm.nop(5)
    asm.sub(5, 0, 5)
    asm.nop(5)
    window._branch_negative(asm, 5, "n3sig_weak")
    # Produce (x + 64) >> 7 without wrapping positive full-scale input.
    # An optional high-half sign mask negates Q only, after rounding.
    asm.mov_d_to_r(2, 2)
    asm.mov32_r(64, "s0")
    window.ingest._set_vconst(asm, 0x00010001, "vi8")
    asm.mov32_d(0xFFFF0000, 0)
    asm.nop(5)
    asm.band(4, 0)
    asm.nop(5)
    asm.vmova_a0_vc0()
    asm.nop(2)
    asm.vfill(0, "vi9")
    asm.vmovi(-6, 0)
    asm.vmovi(-1, 1)
    scan._begin_unpack(asm, "n3_q3_detail_end")
    for i in range(4):
        asm.vshiftw(i, 0, i)
    for i in range(4):
        asm.vadd16(i, 8, i)
    for i in range(4):
        asm.vshiftw(i, 1, i)
    for i in range(4):
        asm.vxor(i, 9, i)
    for i in range(4):
        asm.vsub16(i, 9, i)
    scan._end_unpack(asm, "n3_q3_detail_end")
    # Only a low-power native sample has both Q3 codes and finer
    # signed halves. The negative score delta is a nonzero retry flag.
    asm.label("n3sig_weak")
    layout.emit_store_state(asm, layout.HEADER_RETRY - layout.N3_PHY_STATE_DMEM, 5)
    asm.br("n3_q3_legacy_unpack")
    asm.nop(2)
    asm.label("n3_q3_classify_header")
    asm.mov32_r(layout.N3_PHY_FRAME_DMEM, "r0")
    asm.label("n3_q3_header_from_r0")
    asm.mov32_r(layout.HEADER_RETRY, "r3")
    asm.mov32_d(0, 0)
    asm.mov32_r(layout.HEADER_IQ, "r1")
    asm.mov32_d(HEADER_SAMPLES, 2)
    asm.nop(5)
    asm.stw(0, 3, post_inc=False)
    asm.call_label("sub_n3_q3_decode_frame")
    asm.nop(2)
    asm.label("n3sig_classify_iq")
    state = layout.HEADER_STATE - layout.N3_PHY_STATE_DMEM
    carrier.emit_estimate_cfo(asm, iq=layout.HEADER_IQ, state=state, prefix="n3sig")
    carrier.emit_correct_cfo(
        asm,
        iq=layout.HEADER_IQ,
        state=state,
        first=192,
        count=(HEADER_SAMPLES - 192) // 16,
        nco=layout.HEADER_NCO,
        prefix="n3sig",
        vector_nco=resident,
    )
    for index, sample in enumerate((192, 256, 416, 496)):
        asm.mov32_d(layout.HEADER_IQ + 4 * sample, 10)
        asm.nop(5)
        fft64.emit_call(asm, 10, layout.HEADER_FFT + index * 256)

    if getattr(asm, "q3_wide", False):
        from . import ht40

        ht40.header(asm)

    # Sign of Im(HT-SIG * conj(L-LTF1 + L-LTF2)), before removing
    # legacy BPSK signs. Guard tones, pilots and DC have mask zero.
    for reg, address in enumerate(
        (
            layout.HEADER_FFT,
            layout.HEADER_FFT + 256,
            layout.HEADER_FFT + 512,
            HEADER_MASKS,
            layout.HEADER_SUM,
        )
    ):
        asm.mov32_r(address, f"r{reg}")
    asm.mov32_r(64, "s0")
    asm.vlbf(1, "vps0")
    asm.vlbf(3, "vmsn0")
    asm.vmovi(2, 0)
    asm.vmovi(3, 1)
    asm.vmovi(-31, 2)
    asm.nop(4)
    for group in range(8):
        if group == 4:
            asm.mov32_r(layout.HEADER_FFT, "r0")
            asm.mov32_r(layout.HEADER_FFT + 256, "r1")
            asm.nop(4)
        for i in range(4):
            asm.vlddw(i, i, mode="s0")
        asm.vadd16(0, 1, 6)
        asm.vshiftw(2, 1, 2, logical=True)
        asm.nop(2)
        asm.vshiftw(6, 0, 6, logical=True)
        asm.nop(3)
        asm.vmpyxp_conj(2, 6, 7)
        asm.nop(4)
        asm.vshift(7, 2, 7)
        asm.nop(3)
        asm.vand(7, 3, 7)
        asm.nop(3)
        if group % 2 == 0:
            asm.vxor(7, 7, 8)
            asm.nop(3)
            asm.vadd32(8, 7, 8)
        else:
            asm.vadd32(8, 7, 8)
            asm.nop(3)
            asm.vstdw(8, 4, mode="s0")
        asm.nop(2)
    # Each 32-bin half contributes a disjoint set of bits.
    for half in range(4):
        _emit_sum16(asm, layout.HEADER_SUM + half * 64)
        asm.mov32_r(layout.HEADER_SIGNS + half * 4, "r1")
        asm.nop(4)
        asm.stw(0, 1, post_inc=False)
    _emit_classify_signs(asm, full_size_first=full_size_first)
    _emit_soft_fallback(asm)
    window._branch_zero(asm, 6, "n3sig_maybe_retry")
    asm.label("n3sig_complete")
    layout.load_word(asm, scan.RPC_MBOX_CMD_ADDR, 4)
    window._branch_zero(asm, 4, "n3_q3_test_after_header")
    base = window.TRACE - window.N3_Q3_WINDOW_STATE_DMEM
    window._emit_store_state(asm, base + window.TR_LENGTH, 6)
    for i, addr in enumerate(
        (
            layout.HEADER_STATE + layout.ST_CFO_Q29,
            layout.HEADER_SIGNS,
            layout.HEADER_SIGNS + 4,
            layout.HEADER_SIGNS + 8,
            layout.HEADER_SIGNS + 12,
        )
    ):
        layout.load_word(asm, addr, 4)
        window._emit_store_state(asm, base + window.TR_CFO + i * 4, 4)
    _emit_header_peaks(asm)
    emit_profile_address(asm, 6, "n3_q3_header_miss")
    asm.ldw(0, 5, post_inc=False)
    asm.mov32_d(0xFFFF, 4)
    asm.nop(5)
    asm.band(4, 5)
    asm.nop(5)
    asm.br("n3_q3_header_selected")
    asm.nop(2)
    # A failed Q3 decision gets one retry at the payload's Q4
    # precision. Clear permission before re-entering the classifier.
    # The template, error limits, FCS and payload checks are unchanged.
    asm.label("n3sig_maybe_retry")
    layout.load_word(asm, layout.HEADER_RETRY, 4)
    window._branch_zero(asm, 4, "n3sig_complete")
    layout.emit_store_state(asm, layout.HEADER_RETRY - layout.N3_PHY_STATE_DMEM, 6)
    # A second classifier pass costs about half a tile. Repeated false
    # preambles can otherwise consume the margin to the half-ring guard.
    # Take this optional pass only with at most four granted tiles due.
    layout.load_word(asm, backlog_addr, 4)
    asm.sub_imm(4, layout.HEADER_RETRY_MAX_BACKLOG + 1, 4)
    asm.nop(5)
    window._branch_negative(asm, 4, "n3sig_retry_q4")
    asm.br("n3sig_complete")
    asm.nop(2)
    asm.label("n3sig_retry_q4")
    asm.mov32_r(layout.N3_PHY_FRAME_DMEM, "r0")
    asm.mov32_r(layout.HEADER_IQ, "r1")
    asm.mov32_d(HEADER_SAMPLES, 2)
    asm.nop(5)
    asm.call_label("mrc_header")
    asm.nop(2)
    asm.br("n3sig_classify_iq")
    asm.nop(2)

    asm.label("sub_n3sig_soft_match")
    soft.emit_match(asm, _emit_sum16)
    asm.ret()
    asm.nop(2)
