# SPDX-License-Identifier: GPL-3.0-or-later
"""Resident FIR for the stock 30.72 MS/s RXDFE rate.

Each aligned block contains sixteen groups of 192 raw samples. A transpose
puts one group in each lane. The five adjacent columns use the project's
125-phase Q13 coefficients. The first output is delayed by two raw samples,
so only four previous words are needed and no future DMA data is read.
"""

from __future__ import annotations

import struct

import ceva_asm as ca

from . import ingest

INPUT = 16 * 192
OUTPUT = 16 * 125
ROW = 192 * 8
RAW = ingest.N3_Q3_RAW_DMEM + 64
FIXTURE = RAW + INPUT * 8
TABLE = FIXTURE + 4096
TRANS = ingest.N3_Q3_COMPACT_DMEM
# The transpose consumes the entire raw block before the FIR reuses it.
FILTERED = ingest.N3_Q3_RAW_DMEM
CONTIG = FILTERED + 0x2000
TILE = CONTIG + 0x2000
HISTORY = 0x6F8C0
STEP, GAP = 1, 3
assert ingest.N3_Q3_RING_BYTES % (INPUT * 8) == 0
assert TABLE + 126 * 32 <= TRANS and TRANS + 196 * 64 <= 0x2C000
assert FILTERED + OUTPUT * 4 <= CONTIG and CONTIG + OUTPUT * 4 <= TILE
assert TILE + 1024 <= FIXTURE
assert ingest.N3_Q3_EXTRA_BYTES + 4 <= HISTORY and HISTORY + 64 <= 0x6F900


def weights() -> list[list[int]]:
    from .resample import phase_weights

    return phase_weights()


def build_table() -> bytes:
    """Five weights and the following input pointer per phase, then a guard."""
    coeff = weights()
    table = bytearray()
    for m in range(125):
        phase = m * 192 % 125
        # Signed real coefficients have zero imaginary halfwords.
        row = [x & 0xFFFF for x in coeff[phase]]
        assert sum(map(abs, coeff[phase])) < 15000  # safe signed Q14 intermediate
        offset = ((m + 1) * 192 // 125) * 64
        table.extend(struct.pack("<8I", *row, TRANS + offset, MRC_TRANS + offset, 0))
    return bytes(table) + bytes(32)  # one guarded coefficient prefetch


# OP32's temporary decoded samples are dead during the OP31 transform.
# Keep the second transpose only until both branches have been filtered.
MRC_TRANS = 0x67F00
QUANTIZED = 0x6C000
COLUMNS = 192 + 4
assert MRC_TRANS + COLUMNS * 64 == 0x6B000
assert QUANTIZED + OUTPUT * 4 <= 0x6E000


def _gather(asm: ca.CevaAsm) -> None:
    """Read the active IQ words from 16 rows, including the four-word halo."""
    from . import diversity, quad

    if asm.q3_wide:
        asm.mov32_r(diversity.WEIGHTS, "r4")
        asm.vlbf(3, "vps0")  # signed complex Q14
    else:
        quad.setup(asm)
    asm.mov32_r(RAW - 32, "r0")
    asm.mov32_r(RAW - 32 + 8 * ROW, "r1")
    asm.mov32_r(TRANS, "r3")
    asm.mov32_r(MRC_TRANS, "r2")
    asm.mov32_r(64, "s0")
    asm.mov32_r(ROW, "s1")
    asm.mov32_r(32 - 7 * ROW, "s2")
    asm.mov32_d(48, 3)
    asm.nop(6)
    asm.mov_lci0(3)
    asm.nop(3)
    asm.bkrep("n3_rs_gather_end")
    if asm.q3_wide:
        asm.vlddw(4, 8)
    else:
        asm.vlddw(4, 8, mode="s0")
        asm.vlddw(4, 9, mode="s0")
        asm.mov32_r(quad.WEIGHTS, "r4")
    if asm.q3_wide:
        for r in range(8):
            mode = "s1" if r != 7 else "s2"
            asm.pkt(ca.enc_vlddw(0, r, mode=mode, unit=0, vu=0), ca.enc_vlddw(1, r, mode=mode, unit=1, vu=1))
        for r in range(8):
            asm.vmpyxp(r, 8, r, conj=False)
    else:
        quad.gather(asm)
    for half in (0, 1):
        r = half * 4
        for k in range(4):
            asm.vtransdw(r, r + 1, r + 2, r + 3, 2 * k, 8 + k, 12 + k, half)
    # HT20 retains both pair beams. U=P+Q drives acquisition. V=P-Q
    # preserves the complementary observation for each data subcarrier.
    # Process V first so U ends in CONTIG.
    if asm.q3_wide:
        for i in range(4):
            asm.vsub16(8 + i, 12 + i, i)
        for i in range(4):
            asm.vstdw(i, 2, mode="s0")
        for i in range(4):
            asm.vadd16(8 + i, 12 + i, 8 + i)
    else:
        # A single butterfly writes both the sum and the difference.
        for i in range(4):
            asm.vaddsub16(8 + i, 12 + i, 8 + i, i)
        for i in range(4):
            asm.vstdw(i, 2, mode="s0")
    for i in range(4):
        if i == 3:
            asm.label("n3_rs_gather_end")
        asm.vstdw(8 + i, 3, mode="s0")
    asm.nop(2)


def _emit_pipelined_fir(asm: ca.CevaAsm) -> None:
    """Overlap the previous phase's saturating double with five new taps.

    v15 carries the rounded half-scale sum between iterations. The first
    store is a dummy zero column. The epilogue emits the last real column.
    """
    assert FILTERED + 126 * 64 <= CONTIG
    asm.vxor(15, 15, 15)
    asm.nop(2)

    def transpose(i):
        off = 2 * (i % 3)
        return ca.enc_vb_vtransdw(5, 5, 5, 5, off, 6 + off, 7 + off, i // 3)

    def multiply(i):
        return ca.enc_va_vmpyxp_conj(i, i + 6, i)

    asm.bkrep("n3_rs_fir_end")
    asm.pkt(ca.enc_vb_vshiftw(15, 1, 3), ca.enc_vlddw(0, 0, mode="s0"))
    asm.pkt(ca.enc_vb_vshiftw(15, 2, 4), ca.enc_vlddw(0, 1, mode="s0"))
    asm.vadd16(15, 15, 15)
    asm.pkt(transpose(0), ca.enc_vlddw(0, 2, mode="s0"))
    asm.pkt(ca.enc_vb_alu("vxor", 3, 4, 3), ca.enc_ldw(4, 5, post_inc=True))
    asm.vxor(4, 13, 4)
    asm.emit(transpose(3))
    asm.vsub16(14, 3, 3)
    asm.vxor(15, 4, 4)
    asm.emit(transpose(1))
    asm.emit(transpose(4))
    asm.pkt(multiply(0), ca.enc_vb_alu("vand", 4, 3, 4))
    asm.pkt(transpose(2), ca.enc_vlddw(0, 3, mode="s0"))
    asm.emit(transpose(5))
    asm.pkt(multiply(1), ca.enc_vb_alu("vxor", 15, 4, 15))
    asm.emit(multiply(2))
    asm.vlddw(0, 4, mode="s0")
    asm.emit(multiply(3))
    asm.emit(multiply(4))
    asm.pkt(ca.enc_vstdw(15, 3, mode="s0"), ca.enc_vb_alu("vadd16", 0, 1, 0))
    asm.pkt(ca.enc_vlddw(1, 5, mode="s1", unit=0, vu=0), ca.enc_vlddw(2, 5, mode="s1", unit=1, vu=1))
    asm.adds_r(4, 28, 4)
    asm.vadd16(2, 3, 2)
    asm.vadd16(4, 12, 4)
    asm.mov_d_to_r(0, 5)
    asm.vadd16(0, 2, 0)
    asm.nop(2)
    asm.label("n3_rs_fir_end")
    asm.vadd16(0, 4, 15)
    asm.nop(2)
    asm.vshiftw(15, 1, 3)
    asm.vshiftw(15, 2, 4)
    asm.vadd16(15, 15, 15)
    asm.nop(1)
    asm.vxor(3, 4, 3)
    asm.vxor(4, 13, 4)
    asm.nop(1)
    asm.vsub16(14, 3, 3)
    asm.vxor(15, 4, 4)
    asm.nop(2)
    asm.vand(4, 3, 4)
    asm.nop(2)
    asm.vxor(15, 4, 15)
    asm.nop(2)
    asm.vstdw(15, 3, mode="s0")
    asm.nop(2)
    asm.vlbf(1, "vps0")


def _filter(asm: ca.CevaAsm) -> None:
    """Compute 125 columns. A 14-bit product shift reserves a guard bit."""
    asm.mov32_r(TABLE, "r2")
    asm.mov32_r(TABLE, "r1")
    # The two independent input pointers share one coefficient row.
    # a7 is nonzero for V and zero for U.
    from . import window

    asm.mov32_r(TRANS, 0)
    asm.mov32_r(TABLE + 20, 4)
    window._branch_zero(asm, 7, "mrc_filter_selected")
    asm.mov32_r(MRC_TRANS, 0)
    asm.mov32_r(TABLE + 24, 4)
    asm.label("mrc_filter_selected")
    asm.mov32_r(32, "s1")
    asm.mov32_r(FILTERED, "r3")
    # Compensate truncation of the five products before restoring scale.
    ingest._set_vconst(asm, 0x00020002, "vo0")
    ingest._set_vconst(asm, 0x7FFF7FFF, "vo1")
    ingest._set_vconst(asm, 0, "vo2")
    asm.vmovi(-14, 1)
    asm.vmovi(-15, 2)
    asm.vlbf(3, "vps0")
    asm.vlbf(3, "vmsn0")
    asm.mov32_d(124, 5)
    asm.nop(6)
    asm.mov_lci0(5)
    asm.nop(3)
    asm.pkt(ca.enc_vlddw(1, 5, mode="s1", unit=0, vu=0), ca.enc_vlddw(2, 5, mode="s1", unit=1, vu=1))
    asm.nop(3)
    _emit_pipelined_fir(asm)
    return


def _scatter(asm: ca.CevaAsm) -> None:
    """Write chronological rows, ending at column 124 without a vector overrun."""
    asm.mov32_r(64, "s0")
    asm.mov32_r(32, "s1")
    asm.mov32_r(4 * 125, "s2")
    asm.mov32_r(64 - 7 * 4 * 125, "s3")
    # Overwrite three identical samples in the last 16-column strip.
    for col in (0, 125 - 16):
        asm.mov32_r(FILTERED + (col + 1) * 64, "r0")
        asm.mov32_r(CONTIG + col * 4, "r4")
        asm.mov32_r(CONTIG + col * 4 + 8 * 125 * 4, "r5")
        # V's transpose is dead after the FIR. Scatter it back over
        # itself, keeping U's original r5 end-pointer check intact.
        from . import window

        window._branch_zero(asm, 7, f"mrc_scatter_{col}")
        asm.mov32_r(MRC_TRANS + col * 4, "r4")
        asm.mov32_r(MRC_TRANS + col * 4 + 8 * 125 * 4, "r5")
        asm.label(f"mrc_scatter_{col}")
        if not col:
            asm.mov32_d(6, 3)
            asm.nop(6)
            asm.mov_lci0(3)
            asm.nop(3)
            asm.bkrep("n3_rs_tiles_end")
        asm.mov32_r(TILE, "r1")
        asm.nop(2)
        for _ in range(2):
            for i in range(8):
                asm.vlddw(0, i, mode="s0")
            for half in (0, 1):
                r = half * 4
                for k in range(4):
                    asm.vtransdw(r, r + 1, r + 2, r + 3, 2 * k, 8 + 2 * k, 9 + 2 * k, half)
            for i in range(8):
                asm.vstdw(8 + i, 1, mode="s0")
        asm.mov32_r(TILE, "r2")
        asm.mov32_r(TILE + 512, "r3")
        asm.nop(3)
        for row in range(8):
            for reg in (0, 4):
                asm.pkt(
                    ca.enc_vlddw(2, reg, mode="s1", unit=0, vu=0),
                    ca.enc_vlddw(3, reg, mode="s1", unit=1, vu=1),
                )
            mode = "s3" if row == 7 else "s2"
            asm.vstdw(0, 4, mode=mode)
            if not col and row == 7:
                asm.label("n3_rs_tiles_end")
            # The private payload path counts the samples actually written.
            # Leave r5 one past the final row instead of rewinding it.
            asm.vstdw(4, 5, mode="s0" if col and row == 7 else mode)
        asm.nop(2)


def emit_mrc(asm: ca.CevaAsm) -> None:
    """One normalized DDMA tile in, two synchronous 20 MS/s streams out.

    Save both transposes before FILTERED aliases RAW. Share the existing
    absolute-address coefficient table and FIR code between passes. No
    scan, decoder yield or second DMA may intervene inside this routine.
    """
    from . import window

    asm.label("sub_n3_rate")
    _gather(asm)
    asm.mov32_d(1, 7)
    asm.label("n3_mrc_filter")
    _filter(asm)
    _scatter(asm)
    window._branch_zero(asm, 7, "n3_mrc_done")
    asm.mov32_d(0, 7)
    asm.br("n3_mrc_filter")
    asm.nop(2)
    asm.label("n3_mrc_done")
    asm.ret()
    asm.nop(2)


def _copy_line(asm: ca.CevaAsm, source: int, dest: int) -> None:
    asm.mov32_r(source, "r0")
    asm.mov32_r(dest, "r1")
    asm.nop(3)
    asm.vlddw(0, 0)
    asm.nop(2)
    asm.vstdw(0, 1)
    asm.nop(3)


def emit_dispatch(
    asm: ca.CevaAsm,
    *,
    dma_timeout: str | None = None,
) -> None:
    """A nonzero a4 selects a fixed tile. Reject malformed calls before DDMA."""
    from . import window

    direct = "n3_rate_direct"
    fail = "n3_rate_reject"
    # The autonomous image must never select the variable-size direct path.
    window._branch_zero(asm, 4, fail if dma_timeout else direct)
    # Check all four arguments. The only legal DDMA spans are the
    # complete 24 KiB tiles in the existing receive ring.
    for reg, expected in ((1, QUANTIZED), (2, OUTPUT), (3, 0x6E000)):
        asm.mov32_d(expected, 5)
        asm.nop(5)
        asm.sub(reg, 5, 5)
        asm.nop(5)
        window._branch_zero(asm, 5, f"n3_rate_checked_{reg}")
        asm.br(fail)
        asm.nop(2)
        asm.label(f"n3_rate_checked_{reg}")
    asm.mov32_d(ingest.RING.base, 5)
    asm.mov32_d(INPUT * 8, 6)
    asm.nop(5)
    asm.sub(0, 5, 7)
    asm.nop(5)
    # The loop is bounded even if a corrupt command supplies a large address.
    asm.mov32_d(ingest.RING.length - INPUT * 8, 5)
    asm.nop(5)
    asm.sub(5, 7, 5)
    asm.nop(5)
    window._branch_negative(asm, 5, fail)
    asm.label("n3_rate_align")
    window._branch_negative(asm, 7, fail)
    window._branch_zero(asm, 7, "n3_rate_aligned")
    asm.sub(7, 6, 7)
    asm.nop(5)
    asm.br("n3_rate_align")
    asm.nop(2)

    asm.label("n3_rate_aligned")
    asm.cmp_eq_imm4(4, STEP, pr=0)
    asm.cmp_eq_imm4(4, GAP, pr=1)
    asm.nop(2)
    asm.br("n3_rate_history", cc="pr0")
    asm.nop(2)
    asm.br("n3_rate_gap", cc="pr1")
    asm.nop(2)
    asm.label(fail)
    asm.mov32_d(0x83, 0)
    asm.br("cmd_done")
    asm.nop(2)

    asm.label("n3_rate_gap")
    asm.mov32_r(HISTORY, "r1")
    ingest._set_vconst(asm, 0, "vi0")
    asm.nop(3)
    asm.vstdw(0, 1)
    asm.nop(3)
    asm.label("n3_rate_history")
    _copy_line(asm, HISTORY, RAW - 64)
    # Re-read the address saved before validating the command. A gap can
    # clobber a0 while clearing the previous tile's filter state.
    asm.mov32_r(ingest.N3_Q3_INPUT_ADDR_DMEM, "r0")
    asm.mov32_d(RAW, 1)
    asm.mov32_d(INPUT * 8, 2)
    asm.nop(3)
    asm.ldw(0, 0, post_inc=False)
    asm.nop(5)
    asm.call_label("sub_ddma_in")
    asm.nop(2)
    if dma_timeout:
        from . import resident

        resident.emit_dma_work(asm)
        asm.call_label("sub_ddma_in_poll")
        asm.nop(2)
        window._branch_zero(asm, 3, dma_timeout)
    from . import unpack

    unpack.normalize(asm)
    _copy_line(asm, RAW + INPUT * 8 - 64, HISTORY)
    from . import diversity, quad

    (diversity if asm.q3_wide else quad).select(asm)
    asm.call_label("sub_n3_rate")
    asm.nop(2)
    unpack.extra(asm)
    from . import mrc

    mrc.guard(asm, 6)
    if dma_timeout:
        resident.emit_payload_route(asm)
    asm.mov32_d(0x6E000, 3)
    asm.mov32_d(QUANTIZED, 10)
    asm.mov32_d(OUTPUT, 2)
    asm.nop(5)
    asm.mov_d_to_r(5, 3)
    asm.call_label("sub_n3_rate_quantize")
    asm.nop(2)
    from . import mrc

    mrc.pack_tile(asm)
    asm.br("n3_q3_publish_ingest")
    asm.nop(2)

    asm.label(direct)
    # Direct resident calls have a 2048-sample scan scratch limit.
    asm.mov32_d(2048, 5)
    asm.mov32_d(15, 6)
    asm.nop(5)
    asm.sub(5, 2, 5)
    asm.band(2, 6)
    asm.nop(5)
    window._branch_negative(asm, 5, fail)
    window._branch_negative(asm, 2, fail)
    window._branch_zero(asm, 2, fail)
    window._branch_zero(asm, 6, "n3_rate_direct_aligned")
    asm.br(fail)
    asm.nop(2)
    asm.label("n3_rate_direct_aligned")
    asm.mov32_r(ingest.N3_Q3_EXTRA_BYTES, "r0")
    asm.nop(3)
    asm.stw(4, 0, post_inc=False)


def build_fixture(*, wide: bool) -> bytes:
    """Two unequal rows, repeated eight times with a circular four-sample prefix."""

    def q3(x: int) -> int:
        return min(3, max(-4, (x + 128) >> 8)) & 7

    coeff = weights()
    source = [
        ((i * 21313 + 29731) % 65536 - 32768, (i * i * 5783 + 843 * i) % 65536 - 32768) for i in range(384)
    ]
    if wide:
        # Leave headroom for the check words occupying the second lane.
        source = [(i >> 3, q >> 3) for i, q in source]
    else:
        # IQ8x4 cold weights have a two-unit lattice. Bound both
        # components to [-512, 510] to leave room for the check words.
        source = [(2 * (i >> 7), 2 * (q >> 7)) for i, q in source]
    data = bytearray()
    for i, (real, imag) in enumerate(source):
        data.extend(struct.pack("<hhI", real, imag, 0xA5A50000 + i))
    for m in range(250):
        pos, phase = divmod(m * 192, 125)
        for axis in range(2):
            value = sum(source[pos - 4 + k][axis] * c // 16384 for k, c in enumerate(coeff[phase]))
            data.extend(struct.pack("<h", max(-32768, min(32767, 2 * (value + 2)))))
        # The odd DMA word carries the independent expected detail code
        # for the mth output. Its low six bits are the public result.
        i, q = struct.unpack_from("<hh", data, len(data) - 4)
        tag = (i & 0xFFC0) | ((q & 0xFFC0) << 16) | 0x80000
        struct.pack_into("<I", data, 8 * m + 4, tag | q3(i) | (q3(q) << 3))
    if not wide:
        from . import quad

        quad.seed_fixture(data, source)
        return bytes(data).ljust(4096, b"\0")
    # Make the cold test exercise complex rotation and both lanes with
    # no extra DMEM. With B fixed by the check words, choose A so that
    # floor(A/2) + floor(j*B/2) equals the reference input componentwise.
    for i, (real, imag) in enumerate(source):
        bi, bq = struct.unpack_from("<hh", data, 8 * i + 4)
        struct.pack_into("<hh", data, 8 * i, 2 * (real - (-bq // 2)), 2 * (imag - (bi // 2)))
    assert len(data) == 4072
    return bytes(data).ljust(4096, b"\0")


def difference_fixture(*, wide: bool) -> bytes:
    """Independent Q14 difference branch for the circular dual FIR test."""
    data = build_fixture(wide=wide)[: 384 * 8]

    # The cold-start weights use +j for B. Wrap like a signed halfword
    # after the two independent products, before the five-tap filter.
    def signed(x: int) -> int:
        return (x + 32768) % 65536 - 32768

    if wide:
        source = struct.iter_unpack("<hhhh", data)
        diff = [(signed(i // 2 - (-bq // 2)), signed(q // 2 - bi // 2)) for i, q, bi, bq in source]
    else:
        # COLD gives 8*z0 + 2j*z1 minus (2*z2 - 2j*z3) for V.
        diff = [
            (8*i - 2*q1 - 2*i2 - 2*q3, 8*q + 2*i1 - 2*q2 + 2*i3)
            for i, q, i1, q1, i2, q2, i3, q3 in struct.iter_unpack("<8b", data)
        ]
    expected = bytearray()
    coeff = weights()
    for m in range(250):
        pos, phase = divmod(m * 192, 125)
        for axis in range(2):
            y = sum(diff[pos - 4 + k][axis] * c // 16384 for k, c in enumerate(coeff[phase]))
            expected.extend(struct.pack("<h", max(-32768, min(32767, 2 * (y + 2)))))
    return bytes(expected).ljust(1024, b"\0")


def emit_selftest(asm: ca.CevaAsm, mask_address: int) -> None:
    """Check all 2000 complex outputs before the ready marker. No DDMA."""
    asm.mov32_r(RAW, "r1")
    asm.mov32_r(64, "s0")
    for i in range(8):
        asm.mov32_r(FIXTURE, "r0")
        asm.mov32_d(47, 1)
        asm.nop(6)
        asm.mov_lci0(1)
        asm.nop(3)
        label = f"n3_rate_seed_{i}"
        asm.bkrep(label)
        asm.vlddw(0, 0, mode="s0")
        asm.nop(2)
        asm.label(label)
        asm.vstdw(0, 1, mode="s0")
        asm.nop(2)
    _copy_line(asm, RAW + INPUT * 8 - 64, RAW - 64)
    asm.call_label("sub_n3_rate")
    asm.nop(2)
    asm.mov32_d(QUANTIZED, 10)
    asm.mov32_d(OUTPUT, 2)
    asm.nop(5)
    asm.call_label("sub_n3_rate_quantize")
    asm.nop(2)
    # Check the count returned in r6 as well as all three streams.
    # The split-test difference mask accumulates every mismatch.
    asm.mov32_r(ingest.N3_Q3_END_PTR, "r0")
    asm.mov32_r(mask_address, "r2")
    asm.mov32_d(OUTPUT, 4)
    asm.mov32_d(63, 5)
    asm.stw_r(6, 0)
    asm.ldw(2, 8, post_inc=False)
    asm.nop(4)
    asm.ldw(0, 9, post_inc=False)
    asm.mov32_r(CONTIG, "r0")
    asm.mov32_r(ingest.N3_Q3_COMPACT_DMEM, "r3")
    asm.mov32_r(QUANTIZED, "r4")
    asm.mov32_d(0, 10)
    asm.nop(2)
    asm.sub(9, 4, 9)
    from . import window

    asm.mov32_r(MRC_TRANS, 6)
    asm.mov32_d(0, 11)
    for i in range(8):
        asm.mov32_r(window.JOIN_DMEM + 0x1000, 7)
        asm.mov32_r(FIXTURE + 384 * 8, "r1")
        asm.mov32_r(FIXTURE, "r5")
        asm.mov32_r(-250, "g6")
        asm.nop(4)
        label = f"n3_rate_check_{i}"
        asm.label(label)
        asm.ld2dw(5, 6, mode="inc")
        asm.pkt(ca.enc_ldw(0, 0, post_inc=True), ca.enc_ldw(1, 1, post_inc=True, unit=1))
        asm.pkt(ca.enc_ldw(3, 2, post_inc=True), ca.enc_ldw(4, 3, post_inc=True, unit=1))
        asm.pkt(ca.enc_ldw(6, 12, post_inc=True), ca.enc_ldw(7, 13, post_inc=True, unit=1))
        asm.adds_r(14, 1, 14)
        asm.nop(4)
        asm.sub(12, 13, 12)
        asm.pkt(ca.enc_sub(0, 1, 0), ca.enc_sub(2, 7, 2, unit=1))
        asm.band(5, 7)
        asm.tsts_bit(6, 31)
        asm.nop(3)
        asm.bor(0, 8)
        asm.bor(2, 9)
        asm.sub(7, 3, 3)
        asm.nop(5)
        asm.bor(3, 10)
        asm.bor(12, 11)
        asm.br(label, cc="prs0")
        asm.nop(4)
    # One sticky error bit each for split/U, detail/count, Q3 and V.
    # A fault in any one of the four still prevents RF activation.
    asm.mov32_d(0, 0)
    for i in range(4):
        window._branch_zero(asm, 8 + i, f"mrc_fir_pass_{i}")
        asm.add_imm(0, 1 << i, 0)
        asm.label(f"mrc_fir_pass_{i}")
        asm.nop(5)
    asm.stw(0, 2, post_inc=False)
    asm.nop(3)
