# SPDX-License-Identifier: GPL-3.0-or-later
"""HT20 pilot tracking and the dual-input STBC to soft-decision kernels."""

from __future__ import annotations

import ceva_asm as ca

from . import layout, scan, window


def emit_rotate_block_q15(asm: ca.CevaAsm) -> None:
    """Leaf-rotate 64 packed complex int16 words by packed Q15 cos/sin."""
    asm.label("sub_n3_phy_rotate64_q15")
    asm.mov_r_r(1, 0)  # separate load/store cursors
    asm.nop(5)
    asm.mov32_r(0x40, "s0")
    asm.mov_a_to_a(0, 10)
    asm.nop(5)
    asm.vlbf(1, "vps0")  # complex product >> 15
    asm.vmova_a0_vc0()
    asm.nop(2)
    asm.vfill(0, "vi8")
    asm.nop(3)

    # 4 x 16 complex lanes, fully unrolled so VA latency is hidden.
    for vreg in ("vi0", "vi1", "vi2", "vi3"):
        asm.vlddw(0, vreg, mode="s0")
    for vreg in ("vi0", "vi1", "vi2", "vi3"):
        asm.vmpyxp(vreg, "vi8", vreg, conj=False)
    asm.nop(3)
    for vreg in ("vi0", "vi1", "vi2", "vi3"):
        asm.vstdw(vreg, 1, mode="s0")
    asm.nop(2)
    asm.ret()
    asm.nop(2)


def emit_packed_pilot_corr(asm: ca.CevaAsm, fft_addr: int, label: str) -> None:
    """Sum four conjugate pilot products using signed halfword multipliers."""
    asm.label(label)
    # Save the polarity in g0. The expected and observed pairs stay packed
    # in a0..3 and a4..7 until both real and imaginary terms have read them.
    asm.mov_d_to_r(8, 14)
    _emit_pilot_dot(asm, fft_addr)
    from . import mrc

    # a0:a1 and r7 are caller-private. Sum both complex pilot
    # correlations before computing one common phase correction.
    save = mrc.PILOTS_V + 64
    assert save + 8 <= layout.N3_PHY_RECOVER_DMEM
    asm.mov32_r(save, 6)
    asm.mov_r_r(1, 7)
    asm.nop(3)
    asm.st2dw(0, 6)
    _emit_pilot_dot(asm, mrc.other_fft(fft_addr))
    asm.mov32_r(save, 6)
    asm.nop(3)
    asm.ld2dw(6, 2, mode="inc")
    asm.nop(5)
    asm.pkt(ca.enc_add(0, 2, 0, unit=0), ca.enc_add(1, 3, 1, unit=1))
    asm.tsts_bit(0, 31)
    asm.nop(3)
    asm.br(label + "_neg", cc="prs0")
    asm.nop(2)
    asm.ret()
    asm.nop(2)
    asm.label(label + "_neg")
    asm.neg(0, 0)
    asm.neg(1, 1)
    asm.nop(5)
    asm.ret()
    asm.nop(2)


def _emit_pilot_dot(asm: ca.CevaAsm, fft_addr: int) -> None:
    for i, index in enumerate(layout.PILOT_BINS):
        asm.mov32_r(fft_addr + 4 * index, f"r{2 + i}")
    asm.nop(2)
    for i in range(4):
        asm.pkt(
            ca.enc_ldw(1, i, post_inc=True, unit=0),
            ca.enc_ldw(i + 2, i + 4, post_inc=False, unit=1),
        )
    asm.nop(3)
    for i in range(4):
        asm.pkt(
            ca.enc_mpy(i, False, i + 4, False, i + 8, unit=0),
            ca.enc_mpy(i, False, i + 4, True, i + 12, unit=1),
        )
    asm.nop(3)
    for i in range(4):
        asm.pkt(
            ca.enc_mac(i, True, i + 4, True, i + 8, unit=0),
            ca.enc_mpy(i, True, i + 4, False, i, unit=1),
        )
    asm.nop(3)
    for i in range(4):
        asm.sub(i + 12, i, i + 4)
    asm.nop(3)
    for i in range(2):
        asm.pkt(ca.enc_add(8 + i, 10 + i, 8 + i, unit=0), ca.enc_add(4 + i, 6 + i, 4 + i, unit=1))
    asm.nop(5)
    asm.pkt(ca.enc_add(8, 9, 0, unit=0), ca.enc_add(4, 5, 1, unit=1))


def emit_pilot_rotation(asm: ca.CevaAsm) -> None:
    """Return conj(x + iy) / hypot(x, y) in packed Q15 a10."""
    asm.label("sub_n3_phy_pilot_rotation")
    for reg in range(2):
        asm.shift(reg, -31, reg + 2)
        asm.mov_a_to_a(reg + 4, reg)
    asm.nop(5)
    asm.bxor(2, 4)
    asm.bxor(3, 5)
    asm.nop(5)
    asm.sub(4, 2, 4)
    asm.sub(5, 3, 5)
    asm.nop(5)
    asm.bor(5, 4)
    asm.nop(5)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3phy_no_pilots", cc="pr0")
    asm.nop(2)
    # The most common magnitude range needs just one signed shift.
    # A logical shift yielding exactly one uniquely identifies the MSB.
    # Keep the general normalization for the entire remaining range.
    exponents = (22, 21, 20, 23)
    for i, exponent in enumerate(exponents):
        asm.shift(4, -exponent, 5 + i, logical=True)
    asm.nop(2)
    for i in range(4):
        asm.cmp_eq_imm4(5 + i, 1, pr=i)
    asm.nop(2)
    for i, exponent in enumerate(exponents):
        asm.br(f"n3phy_msb_{exponent}", cc=f"pr{i}")
        asm.nop(2)

    # Normalize the two components together. The highest set bit of
    # abs(x) | abs(y) gives the exponent without a scalar divide.
    for shift in (16, 8, 4, 2, 1):
        skip = f"n3phy_pilot_skip_{shift}"
        asm.shift(4, -(9 + shift), 5, logical=True)
        asm.nop(5)
        asm.cmp_eq_zero(5, pr=0)
        asm.nop(2)
        asm.br(skip, cc="pr0")
        asm.nop(2)
        asm.shift(0, -shift, 0)
        asm.shift(1, -shift, 1)
        asm.shift(4, -shift, 4, logical=True)
        asm.nop(5)
        asm.label(skip)
    asm.label("n3phy_pilot_up")
    asm.shift(4, -9, 5, logical=True)
    asm.nop(5)
    asm.cmp_eq_zero(5, pr=0)
    asm.nop(2)
    asm.br("n3phy_pilot_double", cc="pr0")
    asm.nop(2)
    asm.label("n3phy_normalized")

    asm.pkt(
        ca.enc_mpy(0, False, 0, False, 2, unit=0),
        ca.enc_mpy(1, False, 1, False, 3, unit=1),
    )
    asm.mov32_d(layout.N3_PHY_INV_MAG, 4)
    asm.neg(1, 1)
    asm.nop(5)
    asm.add(2, 3, 2)
    asm.nop(5)
    asm.shift(2, -12, 2, logical=True)
    asm.nop(5)
    asm.shift(2, 2, 2)
    asm.nop(5)
    asm.add(4, 2, 2)
    asm.nop(5)
    asm.mov_d_to_r(2, 2)
    asm.nop(3)
    asm.ldw(2, 3, post_inc=False)
    asm.nop(5)
    asm.pkt(
        ca.enc_mpy(0, False, 3, False, 4, unit=0),
        ca.enc_mpy(1, False, 3, False, 5, unit=1),
    )
    asm.mov32_d(0xFFFF, 6)
    asm.nop(5)
    asm.shift(4, -8, 10)
    asm.shift(5, 8, 5, logical=True)
    asm.nop(5)
    asm.band(6, 10)
    asm.mov32_d(0xFFFF0000, 6)
    asm.nop(5)
    asm.band(6, 5)
    asm.nop(5)
    asm.bor(5, 10)
    asm.nop(5)
    asm.ret()
    asm.nop(2)

    asm.label("n3phy_pilot_double")
    for reg in (0, 1, 4):
        asm.shift(reg, 1, reg)
    asm.nop(5)
    asm.br("n3phy_pilot_up")
    asm.nop(2)
    asm.label("n3phy_no_pilots")
    asm.mov32_d(32767, 10)
    asm.nop(5)
    asm.ret()
    asm.nop(2)
    for exponent in exponents:
        asm.label(f"n3phy_msb_{exponent}")
        asm.shift(0, 9 - exponent, 0)
        asm.shift(1, 9 - exponent, 1)
        asm.nop(3)
        asm.br("n3phy_normalized")
        asm.nop(2)


def _emit_interleaved_bins(asm: ca.CevaAsm, base: int) -> None:
    """Gather across pilot holes without draining the accumulators at each hole."""
    # Each group of eight bins uses at most two contiguous runs. Alternate
    # between two I/Q pointer pairs. Set up the next run while waiting for
    # the final load and before storing the current group.
    runs = []
    sources = []
    for i, tone in enumerate(layout.DATA_BINS):
        if not i or tone != layout.DATA_BINS[i - 1] + 1:
            runs.append(tone)
        sources.append(len(runs) - 1)

    def prepare(n: int) -> None:
        ptr = 1 + 3 * (n % 2)
        asm.mov32_r(base + runs[n] * 4, ptr)
        asm.mov32_r(base + 0x100 + runs[n] * 4, ptr + 1)

    prepare(0)
    prepare(1)
    asm.mov32_r(16, "s1")
    asm.adds_r(0, 8, 3)
    ready = 1
    for start in range(0, len(sources), 8):
        group = sources[start : start + 8]
        assert len(group) % 2 == 0 and ready - 1 <= group[0] <= group[-1] <= ready
        for i, n in enumerate(group):
            ptr = 1 + 3 * (n % 2)
            asm.pkt(
                ca.enc_ldw(ptr, 2 * i, post_inc=True, unit=0),
                ca.enc_ldw(ptr + 1, 2 * i + 1, post_inc=True, unit=1),
            )
        delay = 5 - len(group) // 2
        if start + 8 < len(sources) and sources[min(start + 15, len(sources) - 1)] > ready:
            ready += 1
            prepare(ready)
            delay -= 2
        asm.nop(max(0, delay))
        for i in range(0, len(group), 2):
            asm.pkt(ca.enc_st2dw(2 * i, 0, mode="s1", unit=0), ca.enc_st2dw(2 * i + 2, 3, mode="s1", unit=1))


def emit_demap_symbol(asm: ca.CevaAsm) -> None:
    """Interleave I and Q in HT20 data-bin order, advancing r0 by 104 lanes."""
    for symbol in range(2):
        asm.label(f"sub_n3_phy_demap_symbol{symbol}")
        base = layout.N3_PHY_RECOVER_DMEM + symbol * 0x200
        _emit_interleaved_bins(asm, base)
        asm.ret()
        asm.nop(2)
        continue


# The second receiver uses the same 4 x 64 complex sample layout as
# H0/H1/pair0/pair1. Keep it out of both the active gather and OP32.
MRC_RX1 = layout.N3_PHY_RECOVER_DMEM + layout.N3_PHY_RECOVER_BYTES
assert MRC_RX1 + 0x400 <= scan.N3_Q3_SCAN_DECODED_DMEM
assert (layout.N3_PHY_H1_DMEM, layout.N3_PHY_PAIR0_DMEM, layout.N3_PHY_PAIR1_DMEM) == tuple(
    layout.N3_PHY_H0_DMEM + i * 256 for i in (1, 2, 3)
)


def emit_packed_metrics(asm: ca.CevaAsm) -> None:
    """Keep both components in each lane until after QPSK demapping.

    The original matched filter wraps in signed halfwords before expanding
    to int32. abs(-32768) and abs(-32768)+1 fit in *unsigned* halfwords.
    The logical shift below recovers a magnitude <= 16384, so the remaining
    clamp and sign correction are exact in signed halfwords.
    """
    asm.label("n3phy_packed_metrics")
    # Alternate between receivers before advancing to the next vector.
    offset = MRC_RX1 - layout.N3_PHY_H0_DMEM
    asm.mov32_r(offset, "s1")
    asm.mov32_r(64 - offset, "s2")
    for reg, address in enumerate(
        (
            layout.N3_PHY_PAIR0_DMEM,
            layout.N3_PHY_PAIR1_DMEM,
            layout.N3_PHY_H0_DMEM,
            layout.N3_PHY_H1_DMEM,
            layout.N3_PHY_RECOVER_DMEM,
            layout.N3_PHY_RECOVER_DMEM + 0x100,
            layout.N3_PHY_RECOVER_DMEM + 0x200,
            layout.N3_PHY_RECOVER_DMEM + 0x300,
        )
    ):
        asm.mov32_r(address, reg)
    asm.mov32_r(64, "s0")
    asm.vlbf(1, "vps0")
    asm.vlbf(3, "vmsn0")
    window.ingest._set_vconst(asm, 0x00010001, 12)
    window.ingest._set_vconst(asm, 0x00180018, 13)
    for vc, shift in enumerate((-15, -1, 16, -16)):
        asm.vmovi(shift, vc)
    for _ in range(2):
        # Two 16-tone groups, with both symbols kept in vi8..11.
        for group in (8, 10):
            # MRC input uses one shared scale for H and Y on both branches,
            # |component| <= 8192. Four complex products at Q15 then fit
            # in 16 bits. Add before rounding or clipping either branch.
            for mode in ("s1", "s2"):
                dest = 14 if mode == "s2" else group
                for r in (0, 2):
                    asm.pkt(ca.enc_vlddw(r, r, mode=mode), ca.enc_vlddw(r + 1, r + 1, mode=mode, unit=1))
                asm.vmpyxp_conj(0, 2, 4)
                asm.vmpyxp_conj(3, 1, 5)
                asm.vmpyxp_conj(1, 2, 6)
                asm.vmpyxp_conj(3, 0, 7)
                asm.nop(2)
                asm.vadd16(4, 5, dest)
                asm.nop(1)
                asm.vsub16(6, 7, dest + 1)
            asm.nop(1)
            asm.vadd16(group, 14, group)
            asm.vadd16(group + 1, 15, group + 1)
            asm.nop(1)
        # vi0..3 = sign, vi4..7 = clamp mask. Each operation on vi8..11
        # handles I and Q together for 32 independent signed components.
        for i in range(4):
            asm.vshiftw(8 + i, 0, i)
        for i in range(4):
            asm.vxor(8 + i, i, 8 + i)
        for i in range(4):
            asm.vsub16(8 + i, i, 8 + i)
        for i in range(4):
            asm.vadd16(12, 8 + i, 8 + i)
        for i in range(4):
            asm.vshiftw(8 + i, 1, 8 + i, logical=True)
        for i in range(4):
            asm.vsub16(8 + i, 13, 8 + i)
        for i in range(4):
            asm.vshiftw(8 + i, 0, 4 + i)
        for i in range(4):
            asm.vand(8 + i, 4 + i, 8 + i)
        for i in range(4):
            asm.vadd16(13, 8 + i, 8 + i)
        for i in range(4):
            asm.vxor(8 + i, i, 8 + i)
        for i in range(4):
            asm.vsub16(i, 8 + i, 8 + i)
        # Preserve the original four arrays for the data-bin gather.
        for i in range(4):
            asm.vshift(8 + i, 2, i)
        for i in range(4):
            asm.vshift(8 + i, 3, 4 + i)
        for i in range(4):
            asm.vshift(i, 3, i)
        for i in range(4):
            asm.vstdw(i, 4 + 2 * (i & 1), mode="s0")
            asm.vstdw(4 + i, 5 + 2 * (i & 1), mode="s0")
    asm.label("n3phy_packed_end")


def emit_process_symbol(
    asm: ca.CevaAsm,
    fft_addr: int,
    pilot_corr_label: str,
) -> None:
    """Emit FFT, CFO/pilot derotation, angle update for one data symbol."""
    # r0 source sample pointer in a10.
    layout.emit_load_state(asm, layout.ST_SYMBOL, 9)
    # At most 196 data symbols. Both operands fit signed halfwords.
    asm.mov32_d(80 * 4, 11)
    asm.nop(4)
    asm.mpy(9, False, 11, False, 10)
    asm.mov32_d(layout.N3_PHY_IQ_DMEM + 816 * 4, 11)
    asm.nop(5)
    asm.add(10, 11, 10)
    asm.nop(5)
    layout.emit_fft64_direct(asm, 10, fft_addr)
    from . import mrc

    mrc.symbol_fft(asm, fft_addr)
    # One bounded index replaces two independently advanced counters.
    # a14 carries the sign bit until the packed pilot correlation.
    layout.emit_load_state(asm, layout.ST_SYMBOL, 9)
    asm.shift(9, 2, 10)
    asm.add_imm(9, 1, 3)
    asm.mov32_d(layout.N3_PHY_LEGACY_POL, 11)
    asm.nop(5)
    asm.add(10, 11, 10)
    layout.emit_store_state(asm, layout.ST_SYMBOL, 3)
    asm.mov_d_to_r(3, 10)
    asm.mov32_d(0x7FFFFFFF, 10)
    asm.nop(5)
    asm.ldw(3, 14, post_inc=False)
    asm.nop(5)
    asm.band(14, 10)
    asm.nop(5)
    asm.mov_d_to_r(1, 10)
    asm.mov32_r(fft_addr, "r0")
    asm.mov32_d(mrc.PILOTS_V - layout.N3_PHY_PILOT_EXPECT_DMEM, 11)
    asm.nop(5)
    asm.add(10, 11, 11)
    asm.nop(5)
    asm.mov_d_to_r(7, 11)
    asm.nop(5)
    asm.call_label(pilot_corr_label)
    asm.nop(2)
    asm.call_label("sub_n3_phy_pilot_rotation")
    asm.nop(2)
    asm.mov32_r(fft_addr, "r0")
    asm.nop(3)
    asm.call_label("sub_n3_phy_rotate64_q15")
    asm.nop(2)
    # The two projections share the oscillator and phase estimate.
    asm.mov32_r(mrc.other_fft(fft_addr), "r0")
    asm.nop(3)
    asm.call_label("sub_n3_phy_rotate64_q15")
    asm.nop(2)
    return
