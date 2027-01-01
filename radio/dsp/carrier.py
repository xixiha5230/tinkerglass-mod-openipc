# SPDX-License-Identifier: GPL-3.0-or-later
"""Carrier offset estimation, phase rotation and channel smoothing for the N3."""

from __future__ import annotations

import ceva_asm as ca

from . import layout, window
from .profiles import PROFILES


def _branch_on_sign(
    asm: ca.CevaAsm,
    acc: int,
    negative_label: str,
    nonnegative_label: str,
) -> None:
    asm.mov_d_to_r(8, acc)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(negative_label, cc="prs0")
    asm.nop(2)
    asm.br(nonnegative_label)
    asm.nop(2)


def emit_atan2_q29(asm: ca.CevaAsm) -> None:
    """Leaf CORDIC atan2(y=a1, x=a0) -> Q29 radians in a0."""
    prefix = "n3phy_atan"
    done = f"{prefix}_done"
    zero = f"{prefix}_zero"
    y_zero = f"{prefix}_y_zero"
    x_neg = f"{prefix}_x_neg"
    x_nonneg = f"{prefix}_x_nonneg"
    scaled = f"{prefix}_scaled"
    asm.label("sub_n3_phy_atan2_q29")

    asm.mov_a_to_a(2, 0)
    asm.nop(5)
    asm.bor(1, 2)
    asm.nop(5)
    asm.cmp_eq_zero(2, pr=0)
    asm.nop(2)
    asm.br(zero, cc="pr0")
    asm.nop(2)

    asm.cmp_eq_zero(1, pr=0)
    asm.nop(2)
    asm.br(y_zero, cc="pr0")
    asm.nop(2)

    asm.mov_a_to_a(4, 1)
    asm.nop(5)
    _branch_on_sign(asm, 0, x_neg, x_nonneg)
    asm.label(x_nonneg)
    asm.mov32_d(0, 2)
    asm.nop(5)
    asm.br(scaled)
    asm.nop(2)
    asm.label(x_neg)
    asm.neg(0, 0)
    asm.neg(1, 1)
    asm.mov32_d(layout.PI_Q29, 2)
    _branch_on_sign(asm, 4, f"{prefix}_neg_y", f"{prefix}_pos_y")
    asm.label(f"{prefix}_neg_y")
    asm.neg(2, 2)
    asm.nop(5)
    asm.br(scaled)
    asm.nop(2)
    asm.label(f"{prefix}_pos_y")
    asm.nop(2)

    asm.label(scaled)
    # The accumulated correlation can range from a few thousand to several
    # million.  A fixed <<12 overflows signed 32-bit for the Q3 frame, so
    # normalize the larger magnitude into [2^27, 2^29) before the CORDIC.
    asm.shift(0, -31, 3)
    asm.nop(5)
    asm.mov_a_to_a(4, 0)
    asm.nop(5)
    asm.bxor(3, 4)
    asm.nop(5)
    asm.sub(4, 3, 3)  # a3 = abs(x)
    asm.nop(5)
    asm.shift(1, -31, 5)
    asm.nop(5)
    asm.mov_a_to_a(6, 1)
    asm.nop(5)
    asm.bxor(5, 6)
    asm.nop(5)
    asm.sub(6, 5, 4)  # a4 = abs(y)
    asm.nop(5)
    asm.sub(4, 3, 5)  # abs(y) - abs(x)
    asm.nop(5)
    _branch_on_sign(
        asm,
        5,
        f"{prefix}_max_x",
        f"{prefix}_max_y",
    )
    asm.label(f"{prefix}_max_y")
    asm.mov_a_to_a(3, 4)
    asm.nop(5)
    asm.br(f"{prefix}_normalize")
    asm.nop(2)
    asm.label(f"{prefix}_max_x")
    asm.br(f"{prefix}_normalize")
    asm.nop(2)

    asm.label(f"{prefix}_normalize")
    asm.label(f"{prefix}_up_loop")
    asm.mov32_d(1 << 27, 5)
    asm.nop(5)
    asm.sub(3, 5, 6)
    asm.nop(5)
    _branch_on_sign(
        asm,
        6,
        f"{prefix}_up_shift",
        f"{prefix}_down_loop",
    )
    asm.label(f"{prefix}_up_shift")
    asm.shift(0, 1, 0)
    asm.shift(1, 1, 1)
    asm.shift(3, 1, 3)
    asm.nop(5)
    asm.br(f"{prefix}_up_loop")
    asm.nop(2)

    asm.label(f"{prefix}_down_loop")
    asm.mov32_d(1 << 29, 5)
    asm.nop(5)
    asm.sub(3, 5, 6)
    asm.nop(5)
    _branch_on_sign(
        asm,
        6,
        f"{prefix}_values_ready",
        f"{prefix}_down_shift",
    )
    asm.label(f"{prefix}_down_shift")
    asm.shift(0, -1, 0)
    asm.shift(1, -1, 1)
    asm.shift(3, -1, 3)
    asm.nop(5)
    asm.br(f"{prefix}_down_loop")
    asm.nop(2)
    asm.label(f"{prefix}_values_ready")
    asm.nop(5)

    for step, angle in enumerate(layout.ATAN_LUT):
        next_label = f"{prefix}_step_{step}_next"
        pos = f"{prefix}_step_{step}_pos"
        neg = f"{prefix}_step_{step}_neg"
        asm.cmp_eq_zero(1, pr=0)
        asm.nop(2)
        asm.br(done, cc="pr0")
        asm.nop(2)
        _branch_on_sign(asm, 1, neg, pos)

        asm.label(pos)
        asm.shift(1, -step, 3)
        asm.shift(0, -step, 4)
        asm.nop(5)
        asm.add(0, 3, 0)
        asm.sub(1, 4, 1)
        asm.mov32_d(angle, 5)
        asm.nop(5)
        asm.add(2, 5, 2)
        asm.nop(5)
        asm.br(next_label)
        asm.nop(2)

        asm.label(neg)
        asm.shift(1, -step, 3)
        asm.shift(0, -step, 4)
        asm.nop(5)
        asm.sub(0, 3, 0)
        asm.add(1, 4, 1)
        asm.mov32_d(angle, 5)
        asm.nop(5)
        asm.sub(2, 5, 2)
        asm.nop(5)
        asm.label(next_label)

    asm.br(done)
    asm.nop(2)

    asm.label(y_zero)
    _branch_on_sign(asm, 0, f"{prefix}_y_zero_neg", f"{prefix}_y_zero_pos")
    asm.label(f"{prefix}_y_zero_neg")
    asm.mov32_d(layout.PI_Q29, 2)
    asm.nop(5)
    asm.br(done)
    asm.nop(2)
    asm.label(f"{prefix}_y_zero_pos")
    asm.mov32_d(0, 2)
    asm.nop(5)
    asm.br(done)
    asm.nop(2)

    asm.label(zero)
    asm.mov32_d(0, 2)
    asm.nop(5)

    asm.label(done)
    asm.mov_a_to_a(0, 2)
    asm.nop(5)
    asm.ret()
    asm.nop(2)


def emit_nco16(asm: ca.CevaAsm) -> None:
    """Resident CORDIC for phases 1..16. a15 is the signed Q29 increment.

    r0 and r1 initially address the same aligned 64-byte vector. Preserve
    the scalar quadrant, arithmetic shifts, rounding and 32-bit wrap, even
    for an invalid preamble with a very large frequency estimate.
    """
    asm.label("sub_n3_phy_nco16")
    asm.mov32_d(15, 13)
    asm.mov32_d(0, 14)
    asm.vmovi(-31, 2)
    asm.nop(6)
    asm.mov_lci0(13)
    asm.nop(3)
    asm.bkrep("n3phy_nco_angles")
    asm.add(14, 15, 14)
    asm.nop(5)
    asm.label("n3phy_nco_angles")
    asm.stw(14, 0, post_inc=True)
    asm.nop(4)
    asm.vlddw(1, 2)

    # vi2 = residual angle. vi10 and vi11 retain the two sign masks.
    # For a sign mask s, (x XOR s) - s conditionally negates x.
    const = window.ingest._set_vconst
    const(asm, layout.HALF_PI_Q29, 8)
    asm.vshift(2, 2, 10)
    asm.nop(2)
    asm.vxor(2, 10, 2)
    asm.nop(2)
    asm.vsub32(2, 10, 2)
    const(asm, layout.PI_Q29, 9)
    asm.vsub32(2, 8, 11)
    const(asm, 0xFFFFFFFF, 7)
    asm.vsub32(9, 2, 4)
    asm.vshift(11, 2, 11)
    asm.nop(1)
    asm.vxor(2, 4, 4)
    asm.vxor(11, 7, 11)
    asm.nop(2)
    asm.vand(4, 11, 4)
    const(asm, 19_898 << 9, 0)
    asm.vxor(1, 1, 1)
    asm.vxor(2, 4, 2)

    # Each lane takes its own CORDIC direction. Use both old coordinates
    # for the shifts before updating vi0 (x) and vi1 (y).
    for step, angle in enumerate(layout.ATAN_LUT):
        asm.mov32_d(angle, 0)
        asm.vmovi(-step, 1)
        asm.vshift(2, 2, 3)
        asm.nop(1)
        asm.vshift(0, 1, 4)
        asm.vshift(1, 1, 5)
        asm.vmova_a0_vc0()
        asm.nop(1)
        asm.vxor(4, 3, 4)
        asm.vxor(5, 3, 5)
        asm.vfill(0, 6)
        asm.nop(1)
        asm.vsub32(4, 3, 4)
        asm.vsub32(5, 3, 5)
        asm.vxor(6, 3, 6)
        asm.vadd32(1, 4, 1)
        asm.vsub32(0, 5, 0)
        asm.nop(1)
        asm.vsub32(6, 3, 6)
        asm.nop(2)
        asm.vsub32(2, 6, 2)

    const(asm, 256, 8)
    asm.vmovi(-9, 1)
    asm.vmovi(16, 2)
    asm.vadd32(0, 8, 0)
    asm.vadd32(1, 8, 1)
    asm.nop(1)
    asm.vshift(0, 1, 0)
    asm.vshift(1, 1, 1)
    asm.nop(1)
    asm.vxor(0, 11, 0)
    asm.vxor(1, 10, 1)
    asm.nop(1)
    asm.vsub32(0, 11, 0)
    asm.vsub32(1, 10, 1)
    const(asm, 0xFFFF, 8)
    asm.vshift(1, 2, 1, logical=True)
    asm.nop(2)
    asm.vand(0, 8, 0)
    asm.nop(2)
    asm.vxor(0, 1, 0)
    asm.nop(2)
    asm.vstdw(0, 1)
    asm.ret()
    asm.nop(2)


def emit_corr64_raw(asm: ca.CevaAsm) -> None:
    """Exact A * conj(B) in packed signed halves, two samples at a time."""
    asm.label("sub_n3_phy_corr64_raw")
    asm.mov32_d(0, 12)
    asm.mov32_d(0, 13)
    asm.mov32_d(31, 14)
    asm.nop(7)
    asm.mov_lci0(14)
    asm.nop(3)
    asm.bkrep("sub_n3_phy_corr64_end")
    for a in (0, 2):
        asm.pkt(ca.enc_ldw(0, a, post_inc=True), ca.enc_ldw(1, a + 1, post_inc=True, unit=1))
    asm.nop(4)
    for a, p in ((0, 4), (2, 8)):
        asm.pkt(ca.enc_mpy(a, False, a + 1, False, p), ca.enc_mpy(a, True, a + 1, True, p + 1, unit=1))
        asm.pkt(ca.enc_mpy(a, True, a + 1, False, p + 2), ca.enc_mpy(a, False, a + 1, True, p + 3, unit=1))
    asm.nop(3)
    for p in (4, 8):
        asm.pkt(ca.enc_add(p, p + 1, p), ca.enc_sub(p + 2, p + 3, p + 2, unit=1))
    asm.nop(4)
    asm.pkt(ca.enc_add(4, 8, 4), ca.enc_add(6, 10, 6, unit=1))
    asm.nop(4)
    asm.label("sub_n3_phy_corr64_end")
    asm.pkt(ca.enc_add(4, 12, 12), ca.enc_add(6, 13, 13, unit=1))
    asm.nop(5)
    asm.mov_a_to_a(0, 12)
    asm.mov_a_to_a(1, 13)
    asm.nop(5)
    asm.ret()
    asm.nop(2)


def _emit_reconcile_cfo(asm: ca.CevaAsm, prefix: str) -> None:
    """Move the fine estimate into the nearest coarse CFO interval.

    Preserve the half-open tie rule and five-correction limit of the
    original unrolled version. Stop as soon as the offset is in range.
    """
    period = 52_707_178
    loop, add, sub, done = (f"{prefix}_cfo_{s}" for s in ("loop", "add", "sub", "done"))
    again = f"{prefix}_cfo_again"
    asm.mov32_d(5, 9)
    asm.mov32_d(period // 2, 13)
    asm.mov32_d(period, 8)
    asm.label(loop)
    asm.sub(10, 11, 12)
    asm.nop(5)
    asm.pkt(ca.enc_sub(12, 13, 14), ca.enc_add(12, 13, 4, unit=1))
    asm.nop(5)
    window._branch_negative(asm, 4, sub)
    window._branch_negative(asm, 14, done)
    asm.label(add)
    asm.add(11, 8, 11)
    asm.br(again)
    asm.nop(2)
    asm.label(sub)
    asm.sub(11, 8, 11)
    asm.label(again)
    asm.sub_imm(9, 1, 9)
    asm.nop(5)
    window._branch_zero(asm, 9, done)
    asm.br(loop)
    asm.nop(2)
    asm.label(done)


def emit_estimate_cfo(
    asm: ca.CevaAsm,
    *,
    iq: int = layout.N3_PHY_IQ_DMEM,
    state: int = 0,
    prefix: str = "n3phy",
) -> None:
    """Return signed radians/sample in a11, keeping the measurements in DMEM."""
    # Coarse STF autocorrelation, lag 16.
    asm.mov32_r(iq + 80 * 4, "r0")
    asm.mov32_r(iq + 96 * 4, "r1")
    asm.nop(4)
    asm.call_label("sub_n3_phy_corr64_raw")
    asm.nop(2)
    asm.call_label("sub_n3_phy_atan2_q29")
    asm.nop(2)
    asm.shift(0, -4, 10)
    asm.nop(5)
    layout.emit_store_state(asm, state + layout.ST_CFO_COARSE, 10)

    # Raw fine L-LTF correlation over the two 64-sample repetitions.
    asm.mov32_r(iq + 192 * 4, "r0")
    asm.mov32_r(iq + 256 * 4, "r1")
    asm.nop(4)
    asm.call_label("sub_n3_phy_corr64_raw")
    asm.nop(2)
    asm.call_label("sub_n3_phy_atan2_q29")
    asm.nop(2)
    asm.shift(0, -6, 11)
    asm.nop(5)
    layout.emit_store_state(asm, state + layout.ST_CFO_FINE, 11)

    # Reconcile fine modular angle to the nearest coarse ambiguity:
    # period_f = 2*pi/64 in Q29 = 52,707,178.
    layout.emit_load_state(asm, state + layout.ST_CFO_COARSE, 10)
    layout.emit_load_state(asm, state + layout.ST_CFO_FINE, 11)
    _emit_reconcile_cfo(asm, prefix)
    layout.emit_store_state(asm, state + layout.ST_CFO_Q29, 11)


def _emit_frame_mean(
    asm: ca.CevaAsm, *, iq: int = layout.N3_PHY_IQ_DMEM, output: int = 6, prefix: str = "n3phy"
) -> None:
    """Estimate receiver bias before mixing, without over-weighting the preamble."""
    # Sample 64 vectors evenly across the buffered MPDU. The stride in
    # complex words is floor(n/64) >= 16. Thus every read fits in the
    # original frame, even on a short final symbol. A lane accumulates
    # at most 64 * 256. FFT0 is free until the HT-LTF FFT.
    assert all(profile.samples >= 64 * 16 for profile in PROFILES)
    layout.emit_load_state(asm, layout.ST_SAMPLES, 2)
    asm.shift(2, -6, 2, logical=True)
    asm.nop(5)
    asm.shift(2, 2, 2, logical=True)
    asm.mov32_r(iq, "r0")
    asm.mov32_r(layout.N3_PHY_FFT0_DMEM, "r1")
    asm.nop(3)
    asm.pkt(ca.enc_mov_a_to_sc(2, "s0"))
    # Group the two-branch DC estimators in full four-vector steps.
    # Do not depend on a two-instruction repeat with a variable stride.
    asm.mov32_d(15, 2)
    asm.vxor(1, 1, 1)
    asm.nop(6)
    asm.mov_lci0(2)
    asm.nop(3)
    asm.bkrep(prefix + "_mean_end")
    for reg in (0, 2, 3, 4):
        asm.vlddw(0, reg, mode="s0")
    asm.vadd16(0, 2, 0)
    asm.vadd16(3, 4, 3)
    asm.nop(2)
    asm.vadd16(0, 3, 0)
    asm.nop(2)
    asm.label(prefix + "_mean_end")
    asm.vadd16(0, 1, 1)
    asm.nop(2)
    asm.vstdw(1, 1)
    asm.mov32_r(64, "s0")
    asm.mov32_d(15, 2)
    asm.mov32_d(0, 0)
    asm.mov32_d(0, 1)
    asm.mov32_d(1, 5)
    asm.nop(4)
    asm.mov_lci0(2)
    asm.nop(3)
    asm.bkrep(prefix + "_mean_lane_end")
    asm.ldw(1, 4, post_inc=True)
    asm.nop(5)
    asm.label(prefix + "_mean_lane_end")
    asm.pkt(ca.enc_mac(4, False, 5, False, 0, unit=0), ca.enc_mac(4, True, 5, False, 1, unit=1))
    asm.nop(2)
    asm.mov32_d(65535, 2)
    asm.nop(3)
    # The NCO multiplies IQ shifted left by eight. Mean * 256 = sum / 4.
    asm.shift(0, -2, 0)
    asm.shift(1, -2, 1)
    asm.nop(5)
    asm.band(2, 0)
    asm.shift(1, 16, 1, logical=True)
    asm.nop(5)
    asm.bor(1, 0)
    asm.nop(5)
    asm.vmova_a0_vc0()
    asm.nop(2)
    asm.vfill(0, output)
    asm.nop(3)


def emit_smooth_ht(asm: ca.CevaAsm) -> None:
    """Align adjacent tones to each stream's measured phase gradient."""
    asm.mov32_d(0, 0)
    asm.mov32_r(64, "s0")
    asm.nop(2)
    # DC and the seven unused bins carry no HT-LTF pilots. Bin 64
    # supplies the missing upper neighbour of tone -1. All buffers
    # past these columns are scratch until the first data symbol.
    for addr in (layout.N3_PHY_H0_DMEM, layout.N3_PHY_H1_DMEM):
        for k, count in ((0, 1), (29, 7), (64, 1)):
            asm.mov32_r(addr + k * 4, "r0")
            asm.nop(3)
            for _ in range(count):
                asm.stw(0, 0, post_inc=True)
    asm.mov32_r(layout.N3_PHY_FFT0_DMEM + 256, "r0")
    asm.nop(3)
    asm.stw(0, 0)
    for addr in (layout.N3_PHY_H0_DMEM, layout.N3_PHY_H1_DMEM):
        # The two signed HT-LTF half-differences are bounded by 16384.
        # Shifting by three keeps either 64-bin sum below 2^30.
        asm.mov32_r(addr, "r0")
        asm.mov32_r(layout.N3_PHY_FFT0_DMEM, "r1")
        asm.vmovi(-3, 0)
        asm.nop(2)
        for r in range(4):
            asm.vlddw(0, r, mode="s0")
        for r in range(4):
            asm.vshiftw(r, 0, r)
        for r in range(4):
            asm.vstdw(r, 1, mode="s0")
        asm.mov32_r(layout.N3_PHY_FFT0_DMEM + 4, "r0")
        asm.mov32_r(layout.N3_PHY_FFT0_DMEM, "r1")
        asm.nop(3)
        asm.call_label("sub_n3_phy_corr64_raw")
        asm.nop(2)
        asm.call_label("sub_n3_phy_pilot_rotation")
        asm.nop(2)
        # a10 is the conjugate unit vector of sum H[k+1] conj(H[k]).
        asm.mov_a_to_a(0, 10)
        asm.vmovi(-2, 1)
        asm.nop(4)
        asm.vmova_a0_vc0()
        asm.nop(2)
        asm.vfill(0, 11)
        asm.nop(3)
        asm.vshiftw(11, 1, 11)
        asm.vmovi(-1, 0)
        asm.vlbf(1, "vps0")
        for ptr, delta in enumerate((-4, 4, 0, 0)):
            asm.mov32_r(addr + delta, ptr)
        for r in range(4):
            asm.pkt(ca.enc_vlddw(0, r, mode="s0"), ca.enc_vlddw(1, r + 4, mode="s0", unit=1))
        for r in range(8):
            asm.vmpyxp(r, 11, r, conj=r < 4)
        asm.nop(4)
        for r in range(4):
            asm.vadd16(r, r + 4, r)
        for r in range(4, 8):
            asm.vlddw(2, r, mode="s0")
        for r in range(4, 8):
            asm.vshiftw(r, 0, r)
        for r in range(4):
            asm.vadd16(r, r + 4, r)
        for r in range(4):
            asm.vstdw(r, 3, mode="s0")
        asm.nop(3)


def _emit_nco_seeds(asm: ca.CevaAsm, nco: int, state: int, vector: bool) -> int:
    """Return the address of phases 0..15 and leave rotation 16 in a0."""
    if vector:
        # Phase zero is the scalar CORDIC's exact result for zero. Place
        # it just before the aligned vector of phases 1..16 so a single
        # shifted vector load still reads the first sixteen seeds.
        assert nco % 64 == 0
        asm.mov32_r(nco + 60, "r0")
        asm.mov32_r(nco + 64, "r1")
        asm.mov32_d(0x7FFF, 0)
        layout.emit_load_state(asm, state + layout.ST_CFO_Q29, 15)
        asm.stw(0, 0, post_inc=True)
        asm.call_label("sub_n3_phy_nco16")
        asm.nop(2)
        layout.load_word(asm, nco + 124, 0)
        return nco + 60

    asm.mov32_r(nco, "r0")
    asm.mov32_d(0, 14)
    layout.emit_load_state(asm, state + layout.ST_CFO_Q29, 15)
    for lane in range(17):
        asm.mov_a_to_a(0, 14)
        asm.nop(5)
        asm.call_label("sub_n3_phy_sincos_q29")
        asm.nop(2)
        if lane < 16:
            asm.stw(0, 0, post_inc=True)
            asm.add(14, 15, 14)
            asm.nop(5)
    return nco


def emit_correct_cfo(
    asm: ca.CevaAsm,
    *,
    iq: int = layout.N3_PHY_IQ_DMEM,
    first: int = 656,
    count: int | None = None,
    state: int = 0,
    nco: int = layout.N3_PHY_NCO_DMEM,
    prefix: str = "n3phy",
    remove_dc: bool = False,
    vector_nco: bool = False,
) -> None:
    """Derotate time-domain samples before FFT, anchored at HT-LTF1.

    The STF and LTF correlators measure A * conj(B), hence the reported
    angle is already the correction. A single rotation of the FFT bins
    cannot fully separate adjacent carriers at large frequency offsets.
    """
    assert first % 16 == 0

    # Seed 16 Q14 phases and one Q15 rotation per 16 samples. Keeping
    # one guard bit on the running phasors avoids wrap at the axes.
    nco = _emit_nco_seeds(asm, nco, state, vector_nco)
    asm.vmova_a0_vc0()
    asm.mov32_r(nco, "r0")
    asm.mov32_r(64, "s0")
    asm.vfill(0, "vi8")
    asm.vmovi(-1, 1)
    asm.vmovi(8, 2)
    asm.vlddw(0, "vi7")
    dual = remove_dc
    if remove_dc:
        _emit_frame_mean(asm)
    if dual:
        from . import mrc

        _emit_frame_mean(asm, iq=mrc.IQ_V, output=5, prefix="mrc_v")
        mrc.guard(asm, 2)
    asm.mov32_r(iq + first * 4, "r0")
    asm.mov32_r(iq + first * 4, "r1")
    asm.vshiftw("vi7", 1, "vi7")
    asm.vlbf(1, "vps0")
    asm.vlbf(3, "vmsn0")
    if count is None:
        layout.emit_load_state(asm, layout.ST_SAMPLES, 2)
        asm.shift(2, -4, 2, logical=True)
        if dual:
            # layout.emit_load_state uses r2 as its address register.
            asm.mov32_r(mrc.IQ_V + first * 4, 2)
            asm.mov32_r(mrc.IQ_V + first * 4, 3)
        asm.mov32_d(first // 16 + (2 if remove_dc else 1), 3)
        asm.nop(5)
        asm.sub(2, 3, 2)
    else:
        asm.mov32_d(count - 1, 2)
    asm.nop(7)
    asm.mov_lci0(2)
    asm.nop(3)
    if dual:
        # One NCO step for both inputs. Prefetch exactly one vector ahead.
        assert first == 656 and count is None
        asm.pkt(ca.enc_vlddw(0, 0, mode="s0"), ca.enc_vlddw(2, 3, mode="s0", unit=1))
        asm.vshiftw(0, 2, 0, logical=True)
        asm.vshiftw(3, 2, 3, logical=True)
        asm.nop(1)
        asm.vsub16(0, 6, 0)
        asm.vsub16(3, 5, 3)
        asm.nop(2)
        asm.bkrep(prefix + "_cfo_end")
        asm.pkt(ca.enc_vlddw(0, 2, mode="s0"), ca.enc_vlddw(2, 9, mode="s0", unit=1))
        asm.pkt(ca.enc_va_vmpyxp(0, 7, 1, conj=False), ca.enc_vb_vshiftw(2, 2, 2, logical=True))
        asm.pkt(ca.enc_va_vmpyxp(3, 7, 4, conj=False), ca.enc_vb_vshiftw(9, 2, 9, logical=True))
        asm.vmpyxp(7, 8, 7, conj=False)
        asm.vsub16(2, 6, 0)
        asm.vsub16(9, 5, 3)
        asm.vstdw(1, 1, mode="s0")
        asm.label(prefix + "_cfo_end")
        asm.vstdw(4, 3, mode="s0")
        asm.nop(2)
        asm.vmpyxp(0, 7, 1, conj=False)
        asm.vmpyxp(3, 7, 4, conj=False)
        asm.nop(4)
        asm.vstdw(1, 1, mode="s0")
        asm.vstdw(4, 3, mode="s0")
        asm.nop(2)
        return
    if remove_dc:
        # vi0 is already centered. Load the following vector before
        # overwriting the current one. Never read beyond the IQ span.
        assert first == 656 and count is None
        asm.vlddw(0, 0, mode="s0")
        asm.vshiftw(0, 2, 0, logical=True)
        asm.nop(2)
        asm.vsub16(0, 6, 0)
        asm.nop(2)
        asm.bkrep(prefix + "_cfo_end")
        asm.vlddw(0, 2, mode="s0")
        asm.pkt(ca.enc_va_vmpyxp(0, 7, 1, conj=False), ca.enc_vb_vshiftw(2, 2, 2, logical=True))
        asm.vmpyxp(7, 8, 7, conj=False)
        asm.nop(1)
        asm.vsub16(2, 6, 0)
        asm.label(prefix + "_cfo_end")
        asm.vstdw(1, 1, mode="s0")
        asm.nop(2)
        asm.vmpyxp(0, 7, 1, conj=False)
        asm.nop(4)
        asm.vstdw(1, 1, mode="s0")
        asm.nop(2)
        return
    asm.bkrep(prefix + "_cfo_end")
    asm.vlddw(0, "vi0", mode="s0")
    asm.vshiftw("vi0", 2, "vi0", logical=True)
    asm.nop(3)
    asm.vmpyxp("vi0", "vi7", "vi1", conj=False)
    asm.vmpyxp("vi7", "vi8", "vi7", conj=False)
    asm.nop(4)
    asm.label(prefix + "_cfo_end")
    asm.vstdw("vi1", 1, mode="s0")
    asm.nop(2)
