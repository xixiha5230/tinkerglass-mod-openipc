# SPDX-License-Identifier: GPL-3.0-or-later
"""Schedule the CEVA payload stages for the OpenIPC MCS1, STBC1 and LDPC1 profile.

Samples expand into the back of the soft-decision buffer. After the first
slice OP33 can assemble the next frame while OP34 is suspended. The live
path hands decisions to the A55. The power-on test finishes on the DSP."""

from __future__ import annotations

import ceva_asm as ca
import dsp_kernels as kern

from . import carrier, codewords, demap, header, layout, ldpc_fast, scan, window
from .profiles import LONG


def _yield_to(asm: ca.CevaAsm, phase: int, target: str) -> None:
    """Yield with only DMEM live. A zero sequence selects the one-shot ABI."""
    layout.load_word(asm, layout.N3_PHY_RESULT_DMEM + layout.RS_FLAGS, 6)
    window._branch_zero(asm, 6, target)
    layout.emit_store_result_const(asm, layout.RS_PHASE, phase)
    layout.emit_store_result_const(asm, 0, layout.N3_PHY_PENDING_MAGIC)
    asm.mov32_d(0, 0)
    asm.br("cmd_done")
    asm.nop(2)


def _emit_dispatch(asm: ca.CevaAsm) -> None:
    """a0=0 legacy, 1 snapshot READY, 2 resume, 3 replace with 116 bytes. a1=sequence."""
    fail = "n3phy_ldpc_dispatch_fail"
    layout.load_word(asm, layout.RPC_MBOX_A0_ADDR, 4)
    layout.load_word(asm, layout.RPC_MBOX_A1_ADDR, 7)
    layout.load_word(asm, layout.N3_PHY_RESULT_DMEM, 5)
    asm.mov32_d(layout.N3_PHY_PENDING_MAGIC, 6)
    asm.nop(5)
    asm.sub(5, 6, 5)
    asm.nop(5)
    window._branch_zero(asm, 5, "n3phy_resume")
    window._branch_zero(asm, 4, "n3phy_legacy")
    asm.sub_imm(4, layout.PHY_START, 4)
    asm.nop(5)
    window._branch_zero(asm, 4, "n3phy_start")
    asm.br(fail)
    asm.nop(2)
    asm.label("n3phy_start")
    window._branch_zero(asm, 7, fail)
    layout.load_word(asm, window.N3_Q3_WINDOW_RESULT_DMEM + window.RS_TARGET, 8)
    layout.load_word(asm, window.N3_Q3_WINDOW_RESULT_DMEM + window.RS_LENGTH, 9)
    for offset, expected in (
        (window.RS_MAGIC, window.RESULT_MAGIC),
        (window.RS_FLAGS, window.RS_FLAG_READY),
        (window.RS_FILLED, None),
        (window.RS_SEQUENCE, None),
    ):
        layout.load_word(asm, window.N3_Q3_WINDOW_RESULT_DMEM + offset, 4)
        if expected is not None:
            asm.mov32_d(expected, 5)
            asm.nop(5)
        source = 8 if offset == window.RS_FILLED else 7
        asm.sub(4, source if expected is None else 5, 4)
        asm.nop(5)
        asm.cmp_eq_zero(4, pr=0)
        asm.nop(2)
        asm.br(f"n3phy_start_ok_{offset}", cc="pr0")
        asm.nop(2)
        asm.br(fail)
        asm.nop(2)
        asm.label(f"n3phy_start_ok_{offset}")
    asm.br("n3phy_init")
    asm.nop(2)

    asm.label("n3phy_resume")
    window._branch_zero(asm, 7, fail)
    asm.cmp_eq_imm4(4, layout.PHY_REPLACE, pr=0)
    asm.nop(2)
    asm.br("n3phy_replace", cc="pr0")
    asm.nop(2)
    layout.load_word(asm, layout.N3_PHY_RESULT_DMEM + layout.RS_FLAGS, 6)
    asm.sub_imm(4, layout.PHY_RESUME, 4)
    asm.sub(6, 7, 6)
    asm.nop(5)
    asm.bor(6, 4)
    asm.nop(5)
    window._branch_zero(asm, 4, "n3phy_resume_ok")
    asm.br(fail)
    asm.nop(2)
    asm.label("n3phy_resume_ok")
    layout.emit_store_result_const(asm, 0, 0)
    layout.load_word(asm, layout.N3_PHY_RESULT_DMEM + layout.RS_PHASE, 4)
    for phase, target in (
        (layout.PHASE_PAIRS, "n3phy_pair_loop"),
        (layout.PHASE_CODEWORD, "n3phy_codeword"),
        (layout.PHASE_ITERATION, "n3phy_iteration"),
        (layout.PHASE_PACK, "n3phy_pack"),
        (layout.PHASE_CRC, "n3phy_crc"),
    ):
        asm.cmp_eq_imm4(4, phase, pr=0)
        asm.nop(2)
        asm.br(target, cc="pr0")
        asm.nop(2)
    asm.br(fail)
    asm.nop(2)
    # A bounded bench session never wraps a sequence number. Require a
    # newer complete 116-byte frame and a suspended longer job. START
    # below independently checks the window tag, layout and READY flag.
    asm.label("n3phy_replace")
    layout.load_word(asm, layout.N3_PHY_RESULT_DMEM + layout.RS_FLAGS, 6)
    window._branch_zero(asm, 6, fail)
    window._branch_negative(asm, 6, fail)
    window._branch_negative(asm, 7, fail)
    asm.sub(7, 6, 5)
    asm.nop(5)
    window._branch_negative(asm, 5, fail)
    window._branch_zero(asm, 5, fail)
    layout.load_word(asm, layout.N3_PHY_RESULT_DMEM + layout.RS_PHASE, 4)
    window._branch_zero(asm, 4, fail)
    asm.sub_imm(4, layout.PHASE_CRC + 1, 5)
    asm.nop(5)
    window._branch_negative(asm, 5, "n3phy_replace_phase")
    asm.br(fail)
    asm.nop(2)
    asm.label("n3phy_replace_phase")
    window._branch_negative(asm, 4, fail)
    layout.emit_load_state(asm, layout.ST_LENGTH, 4)
    asm.sub_imm(4, 117, 5)
    asm.nop(5)
    window._branch_negative(asm, 5, fail)
    layout.load_word(asm, window.N3_Q3_WINDOW_RESULT_DMEM + window.RS_LENGTH, 4)
    asm.sub_imm(4, 116, 5)
    asm.nop(5)
    window._branch_zero(asm, 5, "n3phy_start")
    asm.br(fail)
    asm.nop(2)
    asm.label("n3phy_legacy")
    asm.mov32_d(0, 7)
    asm.mov32_d(layout.N3_PHY_FRAME_SAMPLES, 8)
    asm.mov32_d(LONG.length, 9)
    asm.label("n3phy_init")


def _emit_profile_init(asm: ca.CevaAsm) -> None:
    """Validate OP33's length and airtime before touching its IQ window."""
    fail = "n3phy_ldpc_dispatch_fail"
    header.emit_profile_address(asm, 9, fail)
    asm.ldw(0, 10, post_inc=True)
    asm.ldw(0, 11, post_inc=False)
    asm.mov32_d(0xFFFF, 4)
    asm.nop(5)
    asm.band(10, 4)
    asm.nop(5)
    asm.sub(4, 8, 5)
    asm.nop(5)
    window._branch_zero(asm, 5, "n3phy_valid_profile")
    asm.br(fail)
    asm.nop(2)
    asm.label("n3phy_valid_profile")
    layout.emit_store_state(asm, layout.ST_SAMPLES, 8)
    layout.emit_store_state(asm, layout.ST_LENGTH, 9)
    for reg, shift, width, field in (
        (10, 16, 7, layout.ST_PAIRS),
        (10, 24, 4, layout.ST_WORDS),
        (10, 28, 1, layout.ST_Z54),
        (11, 0, 10, layout.ST_INFO),
        (11, 10, 11, layout.ST_FOLLOW),
        (11, 21, 4, layout.ST_SHR_EXTRA),
        (11, 25, 4, layout.ST_OTHER_EXTRA),
        (11, 29, 1, layout.ST_REPEATED),
    ):
        if shift:
            asm.shift(reg, -shift, 4, logical=True)
        else:
            asm.mov_a_to_a(4, reg)
        asm.mov32_d((1 << width) - 1, 5)
        asm.nop(5)
        asm.band(5, 4)
        asm.nop(5)
        layout.emit_store_state(asm, field, 4)

    asm.mov32_d(0, 0)
    asm.sub_imm(9, 1, 4)
    asm.sub_imm(9, 4, 5)
    asm.nop(5)
    asm.shift(4, -4, 4, logical=True)
    asm.shift(5, -2, 5, logical=True)
    asm.nop(5)
    asm.sub(0, 4, 4)
    asm.sub(0, 5, 5)
    asm.nop(5)
    layout.emit_store_state(asm, layout.ST_PACK_COUNT, 4)
    layout.emit_store_state(asm, layout.ST_CRC_COUNT, 5)
    for offset, address in (
        (layout.ST_LLR_PTR, layout.N3_PHY_SOFT_DMEM),
        (layout.ST_DECODE_PTR, layout.RESIDENT_DECODED),
    ):
        asm.mov32_d(address, 4)
        asm.nop(5)
        layout.emit_store_state(asm, offset, 4)


def q4_clip(asm: ca.CevaAsm) -> None:
    """Clip biased halfwords to 0..15 at the selected Q4 step.

    Both shifts together discard all six metadata bits. The default
    scale rounds (x + 64) >> 7. vi4..7 are scratch.
    """
    for i in range(4):
        asm.vshiftw(i, 0, i)
    for i in range(4):
        asm.vadd16(i, 8, i)
    for i in range(4):
        asm.vshiftw(i, 1, i)
    for i in range(4):
        asm.vshiftw(i, 2, i + 4)
    for i in range(4):
        asm.vand(i, i + 4, i + 4)
    for i in range(4):
        asm.vsub16(i, i + 4, i)
    for i in range(4):
        asm.vsub16(i, 9, i)
    for i in range(4):
        asm.vshiftw(i, 2, i + 4)
    for i in range(4):
        asm.vand(i, i + 4, i)
    for i in range(4):
        asm.vadd16(i, 9, i)


def q4_output_constants(asm: ca.CevaAsm) -> None:
    window.ingest._set_vconst(asm, 0x00080008, 10)
    window._emit_load_state(asm, window.ST_MIRROR, 4)
    asm.mov32_d(0xFFFF0000, 0)
    asm.nop(5)
    asm.band(4, 0)
    asm.nop(5)
    asm.vmova_a0_vc0()
    asm.nop(2)
    asm.vfill(0, 11)
    asm.nop(3)


def emit_q3_phy_handler(
    asm: ca.CevaAsm,
    tables: kern.FftTableLayout | None,
    matrix: list[list[int]],
    *,
    short_matrix: list[list[int]] | None = None,
    resident: bool = False,
    packed_flag: int | None = None,
) -> None:
    """Emit OP34, with the same kernels for one-shot and cooperative decode."""
    adaptive = short_matrix is not None
    assert not resident or (adaptive and packed_flag is not None)
    from . import mrc

    assert resident and adaptive and tables is None
    mrc.unpack(asm, header=True)
    mrc.unpack(asm, header=False)
    carrier.emit_atan2_q29(asm)
    carrier.emit_nco16(asm)
    carrier.emit_corr64_raw(asm)
    demap.emit_rotate_block_q15(asm)
    pilot_corr = demap.emit_packed_pilot_corr
    pilot_corr(asm, layout.N3_PHY_PAIR0_DMEM, "sub_n3_phy_pilot_corr0")
    pilot_corr(asm, layout.N3_PHY_PAIR1_DMEM, "sub_n3_phy_pilot_corr1")
    demap.emit_pilot_rotation(asm)
    demap.emit_demap_symbol(asm)
    codewords.emit_prepare_columns(asm, 81)
    codewords.emit_prepare_columns(asm, 54)
    codewords.emit_descramble_init(asm)
    codewords.emit_word_pack(asm)
    codewords.emit_crc32_leaf(asm)
    asm.label("sub_n3_phy_ldpc_54_entry")
    ldpc_fast.emit_fast_ldpc_body(
        asm,
        short_matrix,
        z=54,
        label_prefix="n3phy_session_ldpc",
        done_label="n3phy_ldpc_return",
        resident_lq=True,
        retry_label="n3phy_retry",
        packed=True,
        pipelined=resident,
    )
    asm.label("sub_n3_phy_ldpc_81_entry")
    ldpc_fast.emit_fast_ldpc_body(
        asm,
        matrix,
        label_prefix="n3phy_ldpc",
        done_label="n3phy_ldpc_return",
        resident_lq=True,
        retry_label="n3phy_retry",
        packed=adaptive,
        pipelined=resident,
        word_index=layout.N3_PHY_STATE_DMEM + layout.ST_CW,
    )
    asm.label("n3phy_retry")
    mrc.pressure(asm)
    _yield_to(asm, layout.PHASE_ITERATION, "n3phy_ldpc_iter_start")
    asm.label("n3phy_iteration")
    # OP31/32/33 and the dispatcher may clobber all vector controls.
    asm.mov32_r(0x40, "s0")
    asm.vmovi(-15, 0)
    asm.vmovi(-4, 1)
    asm.vmovi(3, 2)
    asm.vmovi(2, 3)
    layout.emit_load_state(asm, layout.ST_Z54, 3)
    asm.cmp_eq_imm4(3, 1, pr=0)
    asm.nop(2)
    asm.br("n3phy_session_ldpc_iter_start", cc="pr0")
    asm.nop(2)
    asm.br("n3phy_ldpc_iter_start")
    asm.nop(2)
    asm.label("n3phy_ldpc_return")
    layout.emit_load_state(asm, layout.ST_CW, 3)
    # A non-codeword must not be descrambled or forwarded. This is an
    # ordinary rejected RF window, not a failed RPC. CP can still rearm.
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br("n3phy_ldpc_failed", cc="pr0")
    asm.nop(2)
    asm.add_imm(3, 1, 3)
    asm.nop(5)
    layout.emit_store_state(asm, layout.ST_CW, 3)
    layout.emit_load_state(asm, layout.ST_WORDS, 4)
    asm.sub(3, 4, 5)
    asm.nop(5)
    asm.cmp_eq_zero(5, pr=0)
    asm.nop(2)
    asm.br("n3phy_pairs_decoded", cc="pr0")
    asm.nop(2)
    asm.br("n3phy_pairs_done")
    asm.nop(2)

    asm.label("do_n3_q3_phy")
    _emit_dispatch(asm)

    # Warm DMEM is explicitly initialized before use.
    asm.mov32_r(layout.N3_PHY_STATE_DMEM, "r2")
    asm.mov32_d(0, 0)
    asm.nop(5)
    for _ in range(layout.ST_BYTES // 4):
        asm.stw(0, 2, post_inc=True)
    asm.nop(2)
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM, "r2")
    asm.mov32_d(0, 0)
    asm.nop(5)
    # Header words are enough until a real decode publishes the MPDU.
    for _ in range(16):
        asm.stw(0, 2, post_inc=True)
    asm.nop(2)
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_FLAGS, "r2")
    asm.nop(3)
    asm.stw(7, 2, post_inc=False)

    _emit_profile_init(asm)

    # This is the only read of the OP33 buffer. The next block can arrive
    # as soon as the initial RPC returns a tagged pending record.
    asm.mov32_r(layout.N3_PHY_FRAME_DMEM, "r0")
    asm.mov32_r(layout.N3_PHY_IQ_DMEM, "r1")
    layout.emit_load_state(asm, layout.ST_SAMPLES, 2)
    # Compact snapshots were expanded into private IQ during dequeue.
    layout.load_word(asm, packed_flag, 4)
    window._branch_zero(asm, 4, "n3phy_live_input")
    asm.br("n3phy_input_ready")
    asm.nop(2)
    asm.label("n3phy_live_input")
    asm.call_label("sub_n3_phy_payload")
    asm.nop(2)
    asm.label("n3phy_input_ready")
    mrc.guard(asm, 1)

    carrier.emit_estimate_cfo(asm)

    # Diagnostic cycles per sample, rounded to signed Q16. The Q29
    # correction itself retains full precision for the time-domain NCO.
    asm.shift(11, -12, 12)
    asm.mov32_d(20861, 13)
    asm.nop(5)
    asm.mpy(12, False, 13, False, 13)
    asm.mov32_d(1 << 17, 14)
    asm.nop(5)
    asm.add(13, 14, 13)
    asm.nop(5)
    asm.shift(13, -18, 13)
    asm.nop(5)
    layout.emit_store_state(asm, layout.ST_CFO_C16, 13)

    carrier.emit_correct_cfo(asm, remove_dc=resident, vector_nco=resident)
    mrc.guard(asm, 3)
    mrc.start_ltfs(asm)

    # OP26-equivalent HT-LTF split (inlined so OP34 remains one call level).
    asm.mov32_r(layout.N3_PHY_FFT0_DMEM, "r0")
    asm.mov32_r(layout.N3_PHY_FFT1_DMEM, "r1")
    asm.mov32_r(layout.N3_PHY_H0_DMEM, "r2")
    asm.mov32_r(layout.N3_PHY_H1_DMEM, "r3")
    asm.mov32_r(layout.N3_CONST_DMEM, "r4")
    asm.mov32_r(0x40, "s0")
    asm.mov32_d(0x00010001, 0)
    asm.nop(4)
    asm.vmova_a0_vc0()
    asm.nop(3)
    asm.vfill(0, "vi8")
    asm.vmovi(-15, 0)
    asm.vmovi(-1, 1)
    asm.nop(5)
    for _chunk in range(4):
        asm.vlddw(0, "vi0", mode="s0", unit=0)
        asm.vlddw(1, "vi1", mode="s0", unit=0)
        asm.vlddw(4, "vi2", mode="s0", unit=0)
        asm.nop(2)
        asm.vxor("vi0", "vi2", "vi3")
        asm.vxor("vi1", "vi2", "vi4")
        asm.nop(3)
        asm.vsub16("vi3", "vi2", "vi3")
        asm.vsub16("vi4", "vi2", "vi4")
        asm.nop(4)
        asm.vaddsub16("vi3", "vi4", "vi5", "vi6")
        asm.nop(3)
        asm.vshiftw("vi6", 0, "vi9")
        asm.nop(3)
        asm.vand("vi9", "vi8", "vi9")
        asm.nop(3)
        asm.vadd16("vi6", "vi9", "vi9")
        asm.nop(3)
        asm.vshiftw("vi9", 1, "vi10")
        asm.vshiftw("vi5", 0, "vi11")
        asm.nop(3)
        asm.vand("vi11", "vi8", "vi11")
        asm.nop(3)
        asm.vadd16("vi5", "vi11", "vi11")
        asm.nop(3)
        asm.vshiftw("vi11", 1, "vo0")
        asm.nop(3)
        asm.vstdw("vi10", 2, mode="s0")
        asm.vstdw("vo0", 3, mode="s0")
        asm.nop(2)
    carrier.emit_smooth_ht(asm)
    mrc.finish_ltfs(asm)

    # Initialize the fixed-profile data-symbol state.  L-SIG and both HT-SIG
    # symbols consume legacy polarity indices 0..2, so data begins at 3.
    layout.emit_store_result_const(asm, layout.RS_PHASE, 0)
    asm.mov32_d(0, 4)
    layout.emit_store_state(asm, layout.ST_SYMBOL, 4)
    layout.emit_store_state(asm, layout.ST_PAIR, 4)
    asm.mov32_d(layout.N3_PHY_SOFT_DMEM, 4)
    layout.emit_store_state(asm, layout.ST_SOFT_POS, 4)

    asm.label("n3phy_yield_pairs")
    mrc.guard(asm, 4)
    _yield_to(asm, layout.PHASE_PAIRS, "n3phy_pair_loop")
    asm.label("n3phy_pair_loop")
    demap.emit_process_symbol(
        asm,
        layout.N3_PHY_PAIR0_DMEM,
        "sub_n3_phy_pilot_corr0",
    )
    demap.emit_process_symbol(
        asm,
        layout.N3_PHY_PAIR1_DMEM,
        "sub_n3_phy_pilot_corr1",
    )
    demap.emit_packed_metrics(asm)

    layout.emit_load_state(asm, layout.ST_SOFT_POS, 10)
    asm.mov_d_to_r(0, 10)
    asm.nop(3)
    asm.call_label("sub_n3_phy_demap_symbol0")
    asm.nop(2)
    asm.call_label("sub_n3_phy_demap_symbol1")
    asm.nop(2)
    asm.mov32_r(layout.N3_PHY_STATE_DMEM + layout.ST_SOFT_POS, "r2")
    asm.nop(3)
    asm.stw_r(0, 2)

    layout.emit_load_state(asm, layout.ST_PAIR, 3)
    asm.add_imm(3, 1, 3)
    asm.nop(5)
    layout.emit_store_state(asm, layout.ST_PAIR, 3)
    layout.emit_load_state(asm, layout.ST_PAIRS, 4)
    asm.sub(3, 4, 5)
    asm.nop(5)
    asm.cmp_eq_zero(5, pr=0)
    asm.nop(2)
    asm.br("n3phy_pairs_done", cc="pr0")
    asm.nop(2)
    asm.mov32_d(layout.PAIRS_PER_SLICE - 1, 4)
    asm.nop(5)
    asm.band(4, 3)
    asm.nop(5)
    window._branch_zero(asm, 3, "n3phy_yield_pairs")
    asm.br("n3phy_pair_loop")
    asm.nop(2)
    asm.label("n3phy_pairs_done")
    mrc.guard(asm, 5)
    from . import handoff

    handoff.pack(asm)
    _yield_to(asm, layout.PHASE_CODEWORD, "n3phy_codeword")
    asm.label("n3phy_codeword")
    layout.emit_load_state(asm, layout.ST_CW, 3)
    layout.emit_load_state(asm, layout.ST_WORDS, 4)
    asm.sub(3, 4, 5)
    asm.nop(5)
    window._branch_negative(asm, 5, "n3phy_word_valid")
    asm.br("n3phy_ldpc_dispatch_fail")
    asm.nop(2)
    asm.label("n3phy_word_valid")
    # Repetition can raise a combined likelihood to 48. Measure the
    # demapper output once, while each observation is still in [-24,24].
    window._branch_zero(asm, 3, "n3phy_first_pair_stats")
    asm.br("n3phy_select_code")
    asm.nop(2)
    asm.label("n3phy_first_pair_stats")
    # During a resident resume the DDMA owns RAW, including layout.HEADER_SUM.
    # OP31 does not touch the transpose workspace until the read finishes.
    header.emit_signal_stats(asm, training=False, scratch=window.ingest.N3_Q3_COMPACT_DMEM)
    asm.label("n3phy_select_code")
    layout.emit_load_state(asm, layout.ST_Z54, 3)
    window._branch_zero(asm, 3, "n3phy_feed_81")
    codewords.emit_feed_word(asm, 54)
    codewords.emit_feed_word(asm, 81)

    # Descramble the contiguous info stream and pack the MPDU directly.
    asm.label("n3phy_pairs_decoded")
    _yield_to(asm, layout.PHASE_PACK, "n3phy_pack")
    asm.label("n3phy_pack")
    asm.mov32_r(layout.RESIDENT_DECODED, "r0")
    asm.nop(4)
    asm.call_label("sub_n3_phy_descramble_init")
    asm.nop(2)
    asm.call_label("sub_n3_phy_descramble_pack")
    asm.nop(2)

    # CRC32 over the payload followed by the four-byte little-endian FCS.
    _yield_to(asm, layout.PHASE_CRC, "n3phy_crc")
    asm.label("n3phy_crc")
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.N3_PHY_RESULT_MPDU_OFS, "r0")
    asm.nop(4)
    asm.call_label("sub_n3_phy_crc32")
    asm.nop(2)
    asm.mov_a_to_a(9, 0)
    asm.nop(5)
    asm.sub(9, 3, 4)
    asm.nop(5)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3phy_fcs_good", cc="pr0")
    asm.nop(2)
    asm.br("n3phy_fcs_bad")
    asm.nop(2)
    asm.label("n3phy_fcs_good")
    asm.mov32_d(1, 5)
    asm.br("n3phy_fcs_store")
    asm.nop(2)
    asm.label("n3phy_fcs_bad")
    asm.mov32_d(0, 5)
    asm.label("n3phy_fcs_store")
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_FCS_CALC, "r2")
    asm.nop(3)
    asm.stw(9, 2, post_inc=True)
    asm.stw(3, 2, post_inc=True)
    asm.stw(5, 2, post_inc=False)
    asm.nop(2)

    # Match the native bridge's default WFB filter before publishing a
    # candidate. Use aligned loads and OR every mismatch into a7.
    asm.mov32_d(0, 6)
    asm.cmp_eq_zero(5, pr=0)
    asm.nop(2)
    asm.br("n3phy_wfb_fail", cc="pr0")
    asm.nop(2)
    mpdu = layout.N3_PHY_RESULT_DMEM + layout.N3_PHY_RESULT_MPDU_OFS
    asm.mov32_r(mpdu, "r0")
    asm.mov32_r(mpdu + 8, "r1")
    asm.mov32_d(0xFFFF, 5)
    asm.nop(3)
    asm.ldw(0, 7, post_inc=False)
    for reg in (1, 2, 3, 4):
        asm.ldw(1, reg, post_inc=True)
    asm.mov32_d(0x0108, 8)
    asm.band(5, 7)  # frame[0:2]
    asm.shift(1, -16, 1, logical=True)
    asm.mov32_d(0xFF, 9)
    asm.mov32_d(int.from_bytes(layout.WFB_CHANNEL, "little"), 10)
    asm.nop(2)
    asm.bxor(8, 7)
    asm.bxor(3, 1)
    asm.shift(3, -16, 3, logical=True)
    asm.band(5, 4)
    asm.bxor(10, 2)  # frame[12:16]
    asm.nop(2)
    asm.band(9, 1)  # frame[10] ^ frame[16]
    asm.shift(4, 16, 4, logical=True)
    asm.nop(3)
    asm.bor(2, 7)
    asm.nop(2)
    asm.bor(4, 3)  # frame[18:22]
    asm.nop(3)
    asm.bor(1, 7)
    asm.nop(2)
    asm.bxor(10, 3)
    asm.nop(5)
    asm.bor(3, 7)
    asm.nop(5)
    asm.cmp_eq_zero(7, pr=0)
    asm.nop(2)
    asm.br("n3phy_wfb_type", cc="pr0")
    asm.nop(2)
    asm.br("n3phy_wfb_fail")
    asm.nop(2)
    asm.label("n3phy_wfb_type")
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.N3_PHY_RESULT_MPDU_OFS + 24, "r0")
    asm.nop(4)
    asm.ldw(0, 1, post_inc=False)
    asm.nop(5)
    asm.mov32_d(0xFF, 4)
    asm.nop(5)
    asm.band(4, 1)
    asm.nop(5)
    asm.sub_imm(1, 1, 4)
    asm.nop(5)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3phy_wfb_ok", cc="pr0")
    asm.nop(2)
    asm.sub_imm(1, 2, 4)
    asm.nop(5)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3phy_wfb_ok", cc="pr0")
    asm.nop(2)
    asm.br("n3phy_wfb_fail")
    asm.nop(2)
    asm.label("n3phy_wfb_ok")
    asm.mov32_d(1, 6)
    asm.label("n3phy_wfb_fail")
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_WFB_STATUS, "r2")
    asm.nop(3)
    asm.stw(6, 2, post_inc=False)

    layout.emit_result_from_state(asm, layout.RS_LDPC_CW, layout.ST_WORDS)
    layout.emit_store_result_const(asm, layout.RS_STATUS, layout.N3_PHY_STATUS_COMPLETE)
    layout.emit_result_from_state(asm, layout.RS_LENGTH, layout.ST_LENGTH)
    layout.emit_result_from_state(asm, layout.RS_SYMBOLS, layout.ST_SYMBOL)
    asm.br("n3phy_publish")
    asm.nop(2)

    asm.label("n3phy_ldpc_failed")
    # The zero-based failed index equals the count of completed words.
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_LDPC_CW, "r2")
    asm.nop(3)
    asm.stw(3, 2, post_inc=False)
    layout.emit_store_result_const(asm, layout.RS_STATUS, layout.N3_PHY_STATUS_LDPC_FAILED)
    # The CP checks the full input shape, including on rejection. Preserve
    # the number actually demapped in layout.ST_SYMBOL for early-exit accounting.
    layout.emit_load_state(asm, layout.ST_PAIRS, 4)
    asm.add(4, 4, 4)
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_SYMBOLS, "r2")
    asm.nop(5)
    asm.stw(4, 2, post_inc=False)

    asm.label("n3phy_publish")
    layout.emit_store_result_const(asm, layout.RS_PHASE, 0)
    layout.emit_load_state(asm, layout.ST_CFO_COARSE, 4)
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_COARSE_Q29, "r2")
    asm.nop(3)
    asm.stw(4, 2, post_inc=False)
    layout.emit_load_state(asm, layout.ST_CFO_FINE, 4)
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_FINE_Q29, "r2")
    asm.nop(3)
    asm.stw(4, 2, post_inc=False)
    layout.emit_load_state(asm, layout.ST_CFO_Q29, 4)
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_CFO_Q29, "r2")
    asm.nop(3)
    asm.stw(4, 2, post_inc=False)
    layout.emit_load_state(asm, layout.ST_CFO_C16, 4)
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.RS_CFO_C16, "r2")
    asm.nop(3)
    asm.stw(4, 2, post_inc=False)
    layout.emit_store_result_const(asm, 0, layout.N3_PHY_RESULT_MAGIC)
    layout.load_word(asm, scan.RPC_MBOX_CMD_ADDR, 4)
    window._branch_zero(asm, 4, "n3_q3_test_after_phy")
    header.emit_trace_fields(
        asm,
        window.LLR_TAG,
        (
            layout.N3_PHY_RESULT_DMEM + layout.RS_FLAGS,
            layout.N3_PHY_RESULT_DMEM + layout.RS_STATUS,
            layout.N3_PHY_RESULT_DMEM + layout.RS_LDPC_CW,
            layout.N3_PHY_STATE_DMEM + layout.ST_LENGTH,
            layout.N3_PHY_RESULT_DMEM + layout.RS_CFO_Q29,
            layout.LLR_METRICS,
            layout.LLR_METRICS + 4,
            layout.LLR_METRICS + 8,
        ),
    )

    asm.mov32_d(0, 0)
    asm.br("cmd_done")
    asm.nop(2)

    asm.label("n3phy_ldpc_dispatch_fail")
    layout.emit_store_result_const(asm, 0, 0)
    layout.emit_store_result_const(asm, layout.RS_STATUS, 0xE1)
    asm.mov32_d(-1, 0)
    asm.br("cmd_done")
    asm.nop(2)
