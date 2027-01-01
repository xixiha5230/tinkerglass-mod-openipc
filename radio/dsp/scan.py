# SPDX-License-Identifier: GPL-3.0-or-later
"""Clean-room N3 CEVA-XC Q3 L-STF acquisition kernel.

OP31 writes one unpacked Q3 code per 32-bit lane.  OP32 decodes a contiguous
block of those codes back to signed complex int16 values (scaled by four, which
round-trips exactly through the hardware Q3 complex multiplier), scans every
16th sample with a 64-sample lag-16 autocorrelation, and refines the best
candidate to a 1-sample L-LTF start in the same local-DMEM record.

OP32 arguments:
  a0 = local DMEM Q3-code source (4 B/sample)
  a1 = local DMEM decoded complex-int16 scratch (4 B/sample)
  a2 = sample count (positive multiple of 16, at most 2048)
  a3 = local DMEM result record

Result record (little endian):
  +0x00 samples processed
  +0x04 grid step                        16
  +0x08 correlation window               64
  +0x0c passing coarse candidates, cleared on an unsuccessful L-LTF search
  +0x10 best coarse start                aligned to 16; 0xffffffff if none
  +0x14 best numerator   (|C|^2 >> 8)
  +0x18 best denominator ((E1*E2) >> 8)
  +0x1c best correlation real part
  +0x20 best correlation imaginary part
  +0x24 best first-window energy
  +0x28 best second-window energy
  +0x2c coarse positions scanned
  +0x30 exact first L-LTF start      0xffffffff if unavailable
  +0x34 exact integer score          0 if unavailable
  +0x38 "S2QS" completion magic, written last

Both streaming paths rank consecutive passing positions, require balanced
powers and accept 3*|C|^2 >= 2*E1*E2. The autonomous native path also
accepts the negative real lag-16 peak expected near the stock IF
(Re(C) < 0 and 3*Re(C)^2 >= E1*E2). For nonnegative peaks it limits the
power in the four 16-sample means to half of E1. Legacy OP32 uses
5*|C|^2 >= 4*E1*E2 and compares scaled scores by cross multiplication.

Exact refinement searches candidate+96..candidate+192 (clamped to a full
192-sample legacy-preamble prefix and the two 64-sample L-LTF windows).  Its
fixed-point score is:

    n1 = |sum(x1 * conj(ref))|^2
    n2 = |sum(x2 * conj(ref))|^2
    nl = |sum(x1 * conj(x2))|^2
    score = (n1 + n2 + nl) >> 16

Each correlation is reduced before the >>8 component scaling, using the same
16-wide, >>4 complex-multiply path as the coarse kernel.  The score fits in
32 bits for Q3 samples. A searched peak must also have two coherent
64-sample long symbols. If this check fails, publish an empty candidate
record. A short tail with no legal search positions retains its coarse hit.
"""

from __future__ import annotations

import math

import ceva_asm as ca

from . import exact, train

RPC_MBOX_CMD_ADDR = 0x00000104
RPC_MBOX_A0_ADDR = 0x00000108
RPC_MBOX_A1_ADDR = 0x0000010C
RPC_MBOX_A2_ADDR = 0x00000110
RPC_MBOX_A3_ADDR = 0x00000114

OP_N3_Q3_SCAN = 32
N3_Q3_SCAN_GRID = 16
N3_Q3_SCAN_WINDOW = 64
N3_Q3_SCAN_MAX_SAMPLES = 2048
N3_Q3_SCAN_RESULT_MAGIC = 0x53513253  # little-endian "S2QS"
N3_Q3_SCAN_RESULT_BYTES = 0x3C
N3_Q3_SCAN_EXACT_LO = 96
N3_Q3_SCAN_EXACT_HI = 192
N3_Q3_SCAN_FRAME_LTF = 192
N3_Q3_SCAN_EXACT_MIN_START = 192

# These buffers live above the N3 LDPC workspace and below the 0x80000 DMEM end.
# OP31 owns 0x6c000..0x6dfff and its completion tuple at 0x6e000.
N3_Q3_SCAN_DECODED_DMEM = 0x00068000
# Leave room for a private scan spanning the end of one block and the
# next preamble. Public OP32 remains limited to 2048 input samples.
N3_Q3_SCAN_CORR_DMEM = 0x0006B000
N3_Q3_SCAN_ENERGY1_DMEM = 0x0006B040
N3_Q3_SCAN_ENERGY2_DMEM = 0x0006B080
N3_Q3_SCAN_EXACT_DMEM = 0x0006B100
N3_Q3_SCAN_REDUCED_DMEM = 0x0006B200
# A rejected exact timing may hide a valid coarse train near an edge.
# OP33 may narrow its private search only if the raw count was zero.
N3_Q3_SCAN_ROUGH_DMEM = N3_Q3_SCAN_REDUCED_DMEM + 0x50
# The private sense bit is latched by OP33 before any boundary rescan.
N3_Q3_SCAN_MIRROR_DMEM = N3_Q3_SCAN_REDUCED_DMEM + 0x54
N3_Q3_SCAN_SWEEP_DMEM = N3_Q3_SCAN_REDUCED_DMEM + 0x60
N3_Q3_MIRROR_LTS = {-2: 0x00016900, 2: 0x00016A00}
N3_Q3_SCAN_LTS_DMEM = 0x00015200
N3_Q3_SHIFTED_LTS = {
    -2: 0x00016500,
    -1: 0x00016600,
    1: 0x00016700,
    2: 0x00016800,
}
N3_Q3_SCAN_RESULT_DMEM = 0x0006F000
N3_Q3_JOIN_SCAN_DMEM = 0x0006F100

# Time-domain L-LTF IDFT values, matching the established N3 PHY reference.
N3_Q3_LTS_TIME_RE = (
    5120,
    -168,
    1302,
    3173,
    692,
    1960,
    -3773,
    -1255,
    3196,
    1748,
    32,
    -4483,
    802,
    1922,
    -737,
    3907,
    2048,
    1210,
    -1874,
    -4301,
    2694,
    2279,
    -1976,
    -1850,
    -1148,
    -3994,
    -4172,
    2460,
    -92,
    -3011,
    3005,
    403,
    -5120,
    403,
    3005,
    -3011,
    -92,
    2460,
    -4172,
    -3994,
    -1148,
    -1850,
    -1976,
    2279,
    2694,
    -4301,
    -1874,
    1210,
    2048,
    3907,
    -737,
    1922,
    802,
    -4483,
    32,
    1748,
    3196,
    -1255,
    -3773,
    1960,
    692,
    3173,
    1302,
    -168,
)

N3_Q3_LTS_TIME_IM = (
    0,
    -3943,
    -3642,
    2713,
    914,
    -2874,
    -1808,
    -3479,
    -848,
    134,
    -3768,
    -1552,
    -1918,
    -490,
    5264,
    -134,
    -2048,
    3222,
    1288,
    2137,
    3026,
    463,
    2664,
    -714,
    -4944,
    -543,
    -672,
    -2426,
    1762,
    3772,
    3469,
    3198,
    0,
    -3198,
    -3469,
    -3772,
    -1762,
    2426,
    672,
    543,
    4944,
    714,
    -2664,
    -463,
    -3026,
    -2137,
    -1288,
    -3222,
    2048,
    134,
    -5264,
    490,
    1918,
    1552,
    3768,
    -134,
    848,
    3479,
    1808,
    2874,
    -914,
    -2713,
    3642,
    3943,
)


def lts_template(bins: int) -> list[tuple[int, int]]:
    """Time-domain reference for an integer multiple of 312.5 kHz."""
    reference = []
    for k, (re, im) in enumerate(zip(N3_Q3_LTS_TIME_RE, N3_Q3_LTS_TIME_IM, strict=True)):
        phase = math.tau * bins * k / 64
        rotated = complex(re, im) * complex(math.cos(phase), math.sin(phase))
        reference.append((round(rotated.real), round(rotated.imag)))
    return reference


def _reload_a0_a4(asm: ca.CevaAsm) -> None:
    asm.mov32_r(RPC_MBOX_A0_ADDR, "r4")
    asm.nop(2)
    asm.ldw(4, 0, post_inc=True)
    asm.ldw(4, 1, post_inc=True)
    asm.ldw(4, 2, post_inc=True)
    asm.ldw(4, 3, post_inc=True)
    asm.nop(4)


def _begin_unpack(asm: ca.CevaAsm, end: str) -> None:
    """Read four vectors per step. Counts are >= 80 and divisible by 16.

    On the first iteration advance by one to four vectors so all later
    groups end at the exact input length. At most three vectors are read
    twice, with separate source and destination regions in every caller.
    """
    asm.sub_imm(2, 16, 0)
    asm.mov32_d(48, 1)
    asm.mov32_r(64, "s0")
    asm.nop(4)
    asm.shift(0, -6, 2, logical=True)
    asm.band(0, 1)
    asm.nop(5)
    asm.shift(1, 2, 1, logical=True)
    asm.nop(5)
    asm.sub_imm(1, 128, 1)
    asm.nop(5)
    asm.mov_a_to_sc(1, "s3")
    asm.mov_lci0(2)
    asm.nop(4)
    asm.bkrep(end)
    for i in range(4):
        asm.vlddw(0, i, mode="s3" if i == 3 else "s0")


def _end_unpack(asm: ca.CevaAsm, end: str) -> None:
    for i in range(4):
        asm.vstdw(i, 1, mode="s3" if i == 3 else "s0")
    asm.label(end)
    asm.mov32_r(64, "s3")
    asm.nop(3)
    asm.ret()
    asm.nop(2)


def _emit_decode(asm: ca.CevaAsm, *, mirror: bool = False) -> None:
    """Decode 16 packed Q3 codes per vector to complex int16 I/Q scaled by 4."""
    label = "sub_n3_q3_decode_conjugate" if mirror else "sub_n3_q3_decode"
    asm.label(label)
    # Caller preloads r0=source, r1=destination; a2 carries the sample count.
    asm.mov_d_to_r(2, 2)
    asm.nop(4)

    end = label + "_end"
    asm.vmovi(13, 0)
    asm.vmovi(-11, 1)
    asm.vmovi(-3, 2)
    asm.vmovi(29, 3)
    _begin_unpack(asm, end)
    for i in range(4):
        asm.vshiftw(i, 0, i + 4, logical=True)
    for i in range(4):
        asm.vshift(i, 2, i, logical=True)
    for i in range(4):
        asm.vshiftw(i + 4, 1, i + 4)
    for i in range(4):
        asm.vshift(i, 3, i, logical=True)
    for i in range(4):
        asm.vshift(i, 1, i)
    for i in range(4):
        if mirror:
            asm.vsub32(i + 4, i, i)
        else:
            asm.vadd32(i + 4, i, i)
    _end_unpack(asm, end)
    return


def _emit_zero_accumulators(asm: ca.CevaAsm, regs: tuple[int, ...]) -> None:
    for index in range(0, len(regs), 2):
        first = regs[index]
        if index + 1 < len(regs):
            second = regs[index + 1]
            asm.pkt(
                ca.enc_sub(first, first, first, unit=0),
                ca.enc_sub(second, second, second, unit=1),
            )
        else:
            asm.sub(first, first, first, unit=0)
    asm.nop(5)


def _emit_train_metric(asm: ca.CevaAsm, no_update: str, offset_if: bool) -> None:
    """Apply the original integer checks to a possible lag-16 match."""
    train.emit_candidate(asm, no_update)
    asm.pkt(
        ca.enc_mpy(2, False, 2, False, 0, unit=0),
        ca.enc_mpy(3, False, 3, False, 1, unit=1),
    )
    asm.mpy(9, False, 8, False, 5)
    asm.nop(4)
    asm.add(0, 1, 4)
    if offset_if:
        asm.shift(0, 1, 6)
    asm.shift(5, -8, 1, logical=True)
    asm.nop(5)
    if offset_if:
        asm.add(6, 0, 6)
        asm.nop(5)
        asm.sub(6, 5, 6)
    # 3*C^2 - 2*E1*E2 = 2*(C^2-E1*E2) + C^2.
    # C^2 <= E1*E2 for the exact integer products, so C^2 >> 8
    # being nonzero implies a nonzero scaled denominator as well.
    asm.sub(4, 5, 7)
    asm.shift(4, -8, 0, logical=True)
    asm.nop(5)
    asm.shift(7, 1, 7)
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br(no_update, cc="pr0")
    asm.nop(2)
    asm.add(7, 4, 7)
    asm.nop(5)
    asm.mov_d_to_r(8, 7)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    if offset_if:
        asm.br("n3_q3_try_if", cc="prs0")
        asm.nop(2)
        asm.br("n3_q3_train_power")
        asm.nop(2)
        asm.label("n3_q3_try_if")
        asm.mov_d_to_r(8, 6)
        asm.nop(4)
        asm.tsts_bit(0, 31)
        asm.nop(2)
        asm.br(no_update, cc="prs0")
        asm.nop(2)
        asm.mov_d_to_r(8, 2)
        asm.nop(4)
        asm.tsts_bit(0, 31)
        asm.nop(2)
        asm.br("n3_q3_train_power", cc="prs0")
        asm.nop(2)
        asm.br(no_update)
        asm.nop(2)
        asm.label("n3_q3_train_power")
    else:
        asm.br(no_update, cc="prs0")
        asm.nop(2)
    # A partial train can have a high normalized correlation at a
    # zero-padded boundary. Require comparable powers in the two halves.
    # 8 * abs(E1 - E2) <= E1 + E2 means min(E1,E2)/max(E1,E2) >= 7/9.
    asm.sub(9, 8, 6)
    asm.add(9, 8, 7)
    asm.nop(5)
    asm.abs(6, 6)
    asm.nop(5)
    asm.shift(6, 3, 6)
    asm.nop(5)
    asm.sub(7, 6, 6)
    asm.nop(5)
    asm.mov_d_to_r(8, 6)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(no_update, cc="prs0")
    asm.nop(2)


def _emit_stf_dc_guard(asm: ca.CevaAsm, no_update: str) -> None:
    """Bypass DC-like trains before the earliest run wins the L-LTF search."""
    # A static offset has nonnegative real lag-16 correlation. Other
    # phases can skip the extra check. Leave the two hop streams alone.
    asm.mov_d_to_r(8, 2)
    asm.mov32_d(N3_Q3_SCAN_DECODED_DMEM, 4)
    asm.shift(12, 2, 5)
    asm.nop(3)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br("n3_q3_stf_not_dc", cc="prs0")
    asm.nop(2)
    asm.add(4, 5, 4)
    asm.mov32_r(N3_Q3_SCAN_EXACT_DMEM, "r3")
    asm.mov32_r(N3_Q3_SCAN_EXACT_DMEM + 32, "r4")
    asm.nop(3)
    asm.mov_d_to_r(2, 4)
    asm.nop(4)
    for i in range(4):
        asm.vlddw(2, i, mode="s0")
    asm.nop(3)
    # Sum each 16-sample short symbol independently. First reduce the
    # eight lanes within each VU, then combine the two partial sums.
    for i in range(4):
        asm.vtransdw(0, 1, 2, 3, 2 * i, 8 + 2 * i, 9 + 2 * i, 0)
    asm.nop(2)
    for step in (1, 2, 4):
        for i in range(8, 16, 2 * step):
            asm.vadd16(i, i + step, i)
        asm.nop(2)
    asm.vstdw(8, 3)
    asm.nop(5)
    asm.vlddw(4, 0)
    asm.nop(3)
    asm.vadd16(8, 0, 0)
    asm.nop(2)
    # Inputs are 4*Q3 and vmpyxp shifts by four, so the low four
    # output words are exactly |sum(hop)|^2 with a zero high half.
    asm.vmpyxp_conj(0, 0, 1)
    asm.nop(4)
    asm.vstdw(1, 3)
    asm.shift(9, 3, 10)
    asm.nop(4)
    asm.ld2dw(3, 4)
    asm.ld2dw(3, 6)
    asm.nop(5)
    asm.pkt(ca.enc_add(4, 5, 4, unit=0), ca.enc_add(6, 7, 6, unit=1))
    asm.nop(5)
    asm.add(4, 6, 4)
    asm.nop(5)
    asm.sub(10, 4, 4)
    asm.nop(5)
    asm.mov_d_to_r(8, 4)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(no_update, cc="prs0")
    asm.nop(2)
    asm.label("n3_q3_stf_not_dc")


def _begin_scan(asm: ca.CevaAsm, label: str, count: int) -> None:
    """Count every position even when a threshold branch skips to the tail."""
    # Hardware returned scanned=1 for an 89-position request. Keep the
    # branch-heavy loops off SQ.bkrep in the Q3 profile. After Q3 decode
    # g6 is free. Hold a negative count there until the last iteration.
    asm.mov32_d(0, 4)
    asm.nop(5)
    asm.sub(4, count, 4)
    asm.nop(5)
    asm.mov_d_to_r(14, 4)
    asm.nop(3)
    asm.label(label + "_body")


def _end_scan(asm: ca.CevaAsm, label: str) -> None:
    asm.adds_r(14, 1, 14)
    asm.nop(4)
    asm.tsts_bit(6, 31)
    asm.nop(2)
    asm.br(label + "_body", cc="prs0")
    asm.nop(2)


def _emit_scan_loop(asm: ca.CevaAsm, loop_count_reg: int, native_input: bool) -> None:
    """Emit the coarse 16-sample-grid scan over decoded complex-int16 samples."""
    asm.mov32_r(0x40, "s0")
    asm.vlbf(15, "vps0")  # complex multiply >> 4; x is scaled by 4
    asm.vlbf(3, "vmsn0")
    asm.nop(5)
    train.emit(asm, N3_Q3_SCAN_DECODED_DMEM, offset_if=native_input)

    streak = N3_Q3_SCAN_REDUCED_DMEM + 0x40
    # Last passing position + grid, current streak and best streak.
    asm.mov32_r(streak, "r5")
    asm.mov32_d(0, 0)
    asm.nop(5)
    for _ in range(3):
        asm.stw(0, 5, post_inc=True)
    loop_end = "n3_q3_scan_loop_end"
    no_update = "n3_q3_scan_no_update"
    update = "n3_q3_scan_update"
    # In a private join, only rank starts with room for the full
    # L-LTF search. A later, clipped HT-STF must not replace a valid
    # boundary L-STF. Keep the original span in a11 for refinement.
    # The 128-sample coarse-only probe still tests every position.
    assert loop_count_reg == 11
    asm.mov_a_to_a(10, 11)
    asm.mov32_d(N3_Q3_JOIN_SCAN_DMEM, 4)
    asm.nop(5)
    asm.sub(15, 4, 4)
    asm.nop(5)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3_q3_trim_join", cc="pr0")
    asm.nop(2)
    asm.br("n3_q3_coarse_ready")
    asm.nop(2)
    asm.label("n3_q3_trim_join")
    skip = (N3_Q3_SCAN_EXACT_HI + 128 - 80) // 16
    asm.sub_imm(11, skip + 1, 4)
    asm.nop(5)
    asm.mov_d_to_r(8, 4)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br("n3_q3_coarse_ready", cc="prs0")
    asm.nop(2)
    asm.sub_imm(11, skip, 10)
    asm.nop(5)
    asm.label("n3_q3_coarse_ready")
    loop_count_reg = 10
    _begin_scan(asm, loop_end, loop_count_reg)
    _emit_train_metric(asm, no_update, native_input)
    _emit_stf_dc_guard(asm, no_update)
    asm.add_imm(14, 1, 14)
    # The short HT training field 560 samples into a packet can have
    # a higher single-window score than its L-STF. Prefer the earliest
    # run of three adjacent 64+16 tests (112 samples). Use the longest
    # available run for a truncated preamble.
    asm.mov32_r(streak, "r5")
    asm.nop(4)
    asm.ldw(5, 4, post_inc=True)
    asm.ldw(5, 5, post_inc=True)
    asm.ldw(5, 7, post_inc=False)
    asm.nop(5)
    asm.cmp_eq_imm4(7, 3, pr=0)
    asm.sub(4, 12, 4)
    asm.nop(2)
    asm.br(no_update, cc="pr0")
    asm.nop(2)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3_q3_scan_consecutive", cc="pr0")
    asm.nop(2)
    asm.mov32_d(0, 5)
    asm.nop(5)
    asm.label("n3_q3_scan_consecutive")
    asm.add_imm(12, N3_Q3_SCAN_GRID, 4)
    asm.add_imm(5, 1, 5)
    asm.mov32_r(streak, "r5")
    asm.nop(5)
    asm.stw(4, 5, post_inc=True)
    asm.stw(5, 5, post_inc=True)
    asm.sub(7, 5, 4)
    asm.nop(5)
    asm.mov_d_to_r(8, 4)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br("n3_q3_scan_better_run", cc="prs0")
    asm.nop(2)
    asm.br(no_update)
    asm.nop(2)
    asm.label("n3_q3_scan_better_run")
    asm.stw(5, 5, post_inc=False)

    asm.label(update)
    asm.mov_d_to_r(5, 15)
    asm.nop(2)
    asm.adds_r(5, 16, 5)
    asm.nop(3)
    # best_start, best_num, best_den, best_re, best_im, best_e1, best_e2.
    asm.stw(12, 5, post_inc=True)
    asm.stw(0, 5, post_inc=True)
    asm.stw(1, 5, post_inc=True)
    asm.stw(2, 5, post_inc=True)
    asm.stw(3, 5, post_inc=True)
    asm.stw(9, 5, post_inc=True)
    asm.stw(8, 5, post_inc=False)
    asm.nop(2)

    asm.label(no_update)
    asm.label(loop_end)
    asm.add_imm(12, N3_Q3_SCAN_GRID, 12)
    asm.nop(2)
    _end_scan(asm, loop_end)


def _emit_vector_dot(
    asm: ca.CevaAsm,
    first_pointer: int,
    second_pointer: int,
    output_offset: int,
) -> None:
    """Reduce one 64-sample complex dot product into one packed vector."""
    asm.mov_d_to_r(0, first_pointer)
    asm.mov_d_to_r(1, second_pointer)
    asm.nop(4)
    asm.vlddw(0, "vi0", mode="s0")
    asm.vlddw(0, "vi1", mode="s0")
    asm.vlddw(0, "vi2", mode="s0")
    asm.vlddw(0, "vi3", mode="s0")
    asm.vlddw(1, "vi4", mode="s0")
    asm.vlddw(1, "vi5", mode="s0")
    asm.vlddw(1, "vi6", mode="s0")
    asm.vlddw(1, "vi7", mode="s0")
    asm.nop(4)
    asm.vmpyxp_conj("vi0", "vi4", "vi8")
    asm.vmpyxp_conj("vi1", "vi5", "vi9")
    asm.vmpyxp_conj("vi2", "vi6", "vi10")
    asm.vmpyxp_conj("vi3", "vi7", "vi11")
    asm.nop(5)
    asm.vadd16("vi8", "vi9", "vi8")
    asm.nop(5)
    asm.vadd16("vi10", "vi11", "vi10")
    asm.nop(5)
    asm.vadd16("vi8", "vi10", "vi8")
    asm.nop(5)
    asm.mov32_r(N3_Q3_SCAN_EXACT_DMEM + output_offset, "r2")
    asm.nop(2)
    asm.vstdw("vi8", 2, mode="none")
    asm.nop(6)


def _emit_reduce_vector_dot(
    asm: ca.CevaAsm,
    vector_offset: int,
    reduced_offset: int,
) -> None:
    """Horizontal sum of 16 packed complex lanes into one 32-bit re/im pair."""
    asm.mov32_r(N3_Q3_SCAN_EXACT_DMEM + vector_offset, "r0")
    asm.nop(2)
    _emit_zero_accumulators(asm, (0, 1, 2, 3))
    for _ in range(8):
        asm.ld2dw(0, 4, mode="inc", unit=0)
        asm.nop(5)
        asm.pkt(
            ca.enc_mac(4, False, 13, False, 0, unit=0),
            ca.enc_mac(4, True, 13, False, 1, unit=1),
        )
        asm.pkt(
            ca.enc_mac(5, False, 13, False, 2, unit=0),
            ca.enc_mac(5, True, 13, False, 3, unit=1),
        )
        asm.nop(5)
    asm.pkt(
        ca.enc_add(0, 2, 0, unit=0),
        ca.enc_add(1, 3, 1, unit=1),
    )
    asm.nop(5)
    asm.mov32_r(N3_Q3_SCAN_REDUCED_DMEM + reduced_offset, "r1")
    asm.nop(2)
    asm.stw(0, 1, post_inc=True)
    asm.stw(1, 1, post_inc=False)
    asm.nop(3)


def _emit_lts_pointer(asm: ca.CevaAsm, dual: bool) -> None:
    """Select the closest integer CFO bin from the lag-16 correlation."""
    # A * conj(B) has phase -pi/2 per subcarrier. Compare the two
    # magnitudes to round to the closest quadrant without atan2.
    asm.mov_d_to_r(5, 15)
    asm.nop(3)
    asm.adds_r(5, 28, 5)
    asm.nop(3)
    asm.ldw(5, 0, post_inc=True)
    asm.ldw(5, 1, post_inc=False)
    asm.nop(5)
    for reg in (0, 1):
        asm.shift(reg, -31, reg + 2)
        asm.mov_a_to_a(reg + 4, reg)
    asm.nop(5)
    asm.bxor(2, 4)
    asm.bxor(3, 5)
    asm.nop(5)
    asm.sub(4, 2, 4)
    asm.sub(5, 3, 5)
    asm.nop(5)
    asm.sub(4, 5, 6)
    asm.nop(5)
    asm.mov_d_to_r(8, 6)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br("n3_q3_lts_one", cc="prs0")
    asm.nop(2)
    asm.mov32_r(N3_Q3_SCAN_LTS_DMEM, "r2")
    asm.cmp_eq_zero(2, pr=0)
    asm.nop(2)
    asm.br("n3_q3_lts_ready", cc="pr0")
    asm.nop(2)
    for bins in (2, 1):
        if bins == 1:
            asm.label("n3_q3_lts_one")
        asm.mov32_r(N3_Q3_SHIFTED_LTS[-bins], "r2")
        if dual and bins in N3_Q3_MIRROR_LTS:
            asm.mov32_r(N3_Q3_MIRROR_LTS[-bins], "r7")
        asm.cmp_eq_zero(3, pr=0)
        asm.nop(2)
        asm.br("n3_q3_lts_ready", cc="pr0")
        asm.nop(2)
        asm.mov32_r(N3_Q3_SHIFTED_LTS[bins], "r2")
        if dual and bins in N3_Q3_MIRROR_LTS:
            asm.mov32_r(N3_Q3_MIRROR_LTS[bins], "r7")
        asm.br("n3_q3_lts_ready")
        asm.nop(2)
    asm.label("n3_q3_lts_ready")


def _emit_ltf_coherence(asm: ca.CevaAsm, reject: str) -> None:
    """Check both long symbols at the winning position, independent of CFO.

    Use unshifted dot products. Each is bounded by 64 * (4^2 + 4^2)
    with Q3 inputs, so both sides of the comparison fit in signed 32 bits.
    Preserve a11 (score), a12 (position), a13 (one) and a15 (result).
    """
    asm.mov32_d(N3_Q3_SCAN_DECODED_DMEM, 8)
    asm.mov32_d(64 * 4, 9)
    asm.shift(12, 2, 7, logical=True)
    asm.nop(5)
    asm.add(8, 7, 8)
    asm.nop(5)
    asm.add(8, 9, 9)
    asm.nop(5)
    pairs = [(8, 9), (8, 8), (9, 9)]
    # The 16-sample lag lies entirely inside the two long symbols.
    asm.add_imm(8, 16 * 4, 10)
    pairs.append((8, 10))
    for index, (left, right) in enumerate(pairs):
        _emit_vector_dot(asm, left, right, 0)
        _emit_reduce_vector_dot(asm, 0, index * 8)
    asm.mov32_r(N3_Q3_SCAN_REDUCED_DMEM, "r0")
    asm.nop(3)
    for reg in range(5):
        asm.ldw(0, reg, post_inc=True)
    asm.ldw(0, 10, post_inc=True)  # imaginary component of E2
    asm.ldw(0, 8, post_inc=True)
    asm.ldw(0, 9, post_inc=False)
    asm.nop(5)
    asm.pkt(
        ca.enc_mpy(0, False, 0, False, 5, unit=0),
        ca.enc_mpy(1, False, 1, False, 6, unit=1),
    )
    asm.mpy(2, False, 4, False, 7)
    asm.nop(5)
    asm.add(5, 6, 5)
    asm.cmp_eq_zero(7, pr=0)
    asm.nop(2)
    asm.br(reject, cc="pr0")
    asm.nop(2)
    # A long repetition of a short sequence is coherent at both
    # lags. Reject it when 2*|C16|^2 exceeds the first symbol's
    # squared energy. The STF should have ended 32 samples ago.
    asm.pkt(
        ca.enc_mpy(8, False, 8, False, 8, unit=0),
        ca.enc_mpy(9, False, 9, False, 9, unit=1),
    )
    asm.mpy(2, False, 2, False, 10)
    asm.nop(5)
    asm.add(8, 9, 8)
    asm.nop(5)
    asm.shift(8, 1, 8)
    asm.nop(5)
    asm.sub(10, 8, 8)
    asm.nop(5)
    asm.mov_d_to_r(8, 8)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(reject, cc="prs0")
    asm.nop(2)
    # Constant Q3 lanes can be perfectly periodic at both lags, yet
    # have no energy correlated with the zero-DC long training symbol.
    # Reject them before they occupy a header window. a2, a4 are the
    # unscaled Q3 energies, while a11 uses both template correlations.
    asm.add(2, 4, 6)
    asm.nop(5)
    asm.shift(6, 5, 6)
    asm.nop(5)
    asm.sub(11, 6, 6)
    asm.nop(5)
    asm.mov_d_to_r(8, 6)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(reject, cc="prs0")
    asm.nop(2)
    asm.shift(5, 1, 6, logical=True)
    asm.nop(5)
    asm.sub(6, 7, 6)
    asm.nop(5)
    asm.mov_d_to_r(8, 6)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br("n3_q3_ltf_weak", cc="prs0")
    asm.nop(2)
    asm.br("n3_q3_ltf_pass")
    asm.nop(2)
    asm.label("n3_q3_ltf_weak")
    asm.add(2, 4, 6)
    asm.nop(5)
    asm.shift(6, 7, 6, logical=True)
    asm.nop(5)
    asm.sub(11, 6, 6)
    asm.nop(5)
    asm.mov_d_to_r(8, 6)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(reject, cc="prs0")
    asm.nop(2)
    asm.shift(5, 3, 5, logical=True)
    asm.shift(7, 1, 6, logical=True)
    asm.nop(5)
    asm.add(6, 7, 7)
    asm.nop(5)
    asm.sub(5, 7, 5)
    asm.nop(5)
    asm.mov_d_to_r(8, 5)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(reject, cc="prs0")
    asm.nop(2)
    asm.label("n3_q3_ltf_pass")


def _emit_clear_candidates(asm: ca.CevaAsm) -> None:
    asm.mov_d_to_r(5, 15)
    asm.nop(2)
    asm.adds_r(5, 12, 5)
    asm.mov32_d(0xFFFFFFFF, 0)
    asm.mov32_d(0, 1)
    asm.nop(5)
    asm.stw(1, 5, post_inc=True)
    asm.stw(0, 5, post_inc=True)
    for _ in range(6):
        asm.stw(1, 5, post_inc=True)
    asm.nop(3)


def _emit_exact_refine(asm: ca.CevaAsm, explicit: bool) -> None:
    """Refine the coarse candidate to a 1-sample L-LTF start."""
    none = "n3_q3_exact_none"
    clamp_lo = "n3_q3_exact_clamp_lo"
    lo_ready = "n3_q3_exact_lo_ready"
    hi_candidate = "n3_q3_exact_hi_candidate"
    lo_check = "n3_q3_exact_lo_check"
    run = "n3_q3_exact_run"
    loop_end = "n3_q3_exact_loop_end"
    no_update = "n3_q3_exact_no_update"
    update = "n3_q3_exact_update"
    publish = "n3_q3_exact_publish"

    # No coarse candidate: publish an empty exact tuple and completion magic.
    asm.cmp_eq_zero(14, pr=0)
    asm.nop(2)
    asm.br(none, cc="pr0")
    asm.nop(2)

    # Reload the selected coarse start from result+0x10.
    asm.mov_d_to_r(5, 15)
    asm.nop(2)
    asm.adds_r(5, 16, 5)
    asm.nop(3)
    asm.ldw(5, 12, unsigned=False)
    asm.nop(5)

    # lo = max(best_start + 96, 192).
    asm.add_imm(12, N3_Q3_SCAN_EXACT_LO, 10)
    asm.nop(5)
    asm.sub_imm(10, N3_Q3_SCAN_EXACT_MIN_START, 0)
    asm.nop(5)
    asm.mov_d_to_r(8, 0)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(clamp_lo, cc="prs0")
    asm.nop(2)
    asm.br(lo_ready)
    asm.nop(2)
    asm.label(clamp_lo)
    asm.mov32_d(N3_Q3_SCAN_EXACT_MIN_START, 10)
    asm.nop(5)
    asm.label(lo_ready)

    # hi = min(best_start + 192, samples - 128).
    asm.sub_imm(11, 128, 0)
    asm.nop(5)
    asm.add_imm(12, N3_Q3_SCAN_EXACT_HI, 12)
    asm.nop(5)
    asm.sub(12, 0, 2)
    asm.nop(5)
    asm.mov_d_to_r(8, 2)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(hi_candidate, cc="prs0")
    asm.nop(2)
    asm.mov_a_to_a(9, 0)
    asm.nop(5)
    asm.br(lo_check)
    asm.nop(2)
    asm.label(hi_candidate)
    asm.mov_a_to_a(9, 12)
    asm.nop(5)

    # No positions when lo > hi.  lo == hi is one valid position.
    asm.label(lo_check)
    asm.sub(10, 9, 0)
    asm.nop(5)
    asm.mov_d_to_r(8, 0)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(run, cc="prs0")
    asm.nop(2)
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br(run, cc="pr0")
    asm.nop(2)
    asm.br(none)
    asm.nop(2)

    asm.label(run)
    # a10 is the current 1-sample position.
    asm.mov32_d(0, 11)
    asm.mov32_d(0xFFFFFFFF, 12)
    asm.mov32_r(N3_Q3_SCAN_REDUCED_DMEM + 0x20, "r0")
    asm.nop(3)
    asm.stw(15, 0, post_inc=False)
    asm.mov32_r(0, "r7")
    _emit_lts_pointer(asm, explicit)
    # Keep the original limits. The inner vector loop consumes a9/a10.
    asm.mov32_r(N3_Q3_SCAN_SWEEP_DMEM, "r0")
    asm.mov32_d(0x7FFFFFFF, 4)
    asm.nop(4)
    asm.stw_r(7, 0)
    asm.adds_r(0, 4, 0)
    asm.nop(3)
    asm.stw(10, 0, post_inc=True)
    asm.stw(9, 0, post_inc=True)
    asm.stw(4, 0, post_inc=False)
    asm.label("n3_q3_exact_template")
    asm.nop(5)
    exact.emit_sweep(asm, N3_Q3_SCAN_DECODED_DMEM)

    # Positions = hi - lo + 1.
    asm.sub(9, 10, 0)
    asm.nop(5)
    asm.add_imm(0, 1, 0)
    asm.nop(5)
    _begin_scan(asm, loop_end, 0)
    exact.emit_score(asm)

    # Keep the first nonzero maximum score (strictly increasing update).
    asm.sub(4, 11, 0)
    asm.nop(5)
    asm.mov_d_to_r(8, 0)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br(no_update, cc="prs0")
    asm.nop(2)
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br(no_update, cc="pr0")
    asm.nop(2)
    asm.label(update)
    asm.mov_a_to_a(11, 4)
    asm.mov_a_to_a(12, 10)
    asm.nop(5)
    asm.label(no_update)
    asm.label(loop_end)
    asm.add_imm(10, 1, 10)
    asm.nop(5)
    _end_scan(asm, loop_end)
    # At the N3 IF, test both spectral orientations on the same
    # samples. Carry the first maximum forward, so a tie keeps the
    # canonical orientation. Consume the alternate pointer once.
    asm.mov32_r(N3_Q3_SCAN_SWEEP_DMEM, "r0")
    asm.nop(3)
    asm.ldw(0, 4, post_inc=False)
    asm.nop(5)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3_q3_exact_swept", cc="pr0")
    asm.nop(2)
    asm.mov_d_to_r(2, 4)
    asm.mov32_d(0, 5)
    asm.nop(5)
    asm.stw(5, 0, post_inc=True)
    asm.ldw(0, 10, post_inc=True)
    asm.ldw(0, 9, post_inc=True)
    asm.stw(11, 0, post_inc=False)
    asm.br("n3_q3_exact_template")
    asm.nop(2)
    asm.label("n3_q3_exact_swept")

    # Restore the result pointer offloaded before the exact loop.
    asm.mov32_r(N3_Q3_SCAN_REDUCED_DMEM + 0x20, "r0")
    asm.nop(2)
    asm.ldw(0, 15, unsigned=False)
    asm.nop(5)

    # If a legal search exists, CP requires either an exact result or a
    # fully empty candidate. One surviving LTF alone can peak 64 samples late.
    reject = "n3_q3_exact_reject"
    asm.cmp_eq_zero(11, pr=0)
    asm.nop(2)
    asm.br(reject, cc="pr0")
    asm.nop(2)
    _emit_ltf_coherence(asm, reject)
    asm.mov32_r(N3_Q3_SCAN_SWEEP_DMEM + 12, "r0")
    asm.mov32_r(N3_Q3_SCAN_MIRROR_DMEM, "r1")
    asm.nop(3)
    asm.ldw(0, 4)
    asm.nop(5)
    asm.sub(4, 11, 4)
    asm.nop(5)
    asm.shift(4, -31, 4)
    asm.nop(5)
    asm.stw(4, 1)
    asm.br(publish)
    asm.nop(2)

    asm.label(reject)
    _emit_clear_candidates(asm)
    asm.label(none)
    asm.mov32_d(0xFFFFFFFF, 12)
    asm.mov32_d(0, 11)
    asm.nop(5)

    asm.label(publish)
    # Write exact fields, then completion magic last.
    asm.mov_d_to_r(5, 15)
    asm.nop(2)
    asm.adds_r(5, 48, 5)
    asm.nop(3)
    asm.stw(12, 5, post_inc=True)
    asm.stw(11, 5, post_inc=True)
    asm.mov32_d(N3_Q3_SCAN_RESULT_MAGIC, 0)
    asm.nop(5)
    asm.stw(0, 5, post_inc=False)
    asm.nop(3)


def emit_q3_scan_handler(
    asm: ca.CevaAsm,
    *,
    prefer_train: bool = False,
    selector: int = RPC_MBOX_CMD_ADDR,
    native_input: bool = False,
) -> None:
    """Emit OP32 and the shared clean-room Q3 decode leaf."""
    assert not native_input or prefer_train
    _emit_decode(asm)
    _emit_decode(asm, mirror=True)

    asm.label("do_n3_q3_scan")
    _reload_a0_a4(asm)
    asm.label("n3_q3_scan_from_args")

    # Preserve result pointer in a15 and decoded scratch base in g7.
    asm.mov_a_to_a(15, 3)
    asm.mov_d_to_r(14, 0)
    asm.mov_d_to_r(15, 1)
    asm.mov32_d(1, 13)
    asm.mov32_d(0, 14)
    asm.mov32_d(0, 12)
    asm.mov_a_to_a(11, 2)
    asm.nop(4)

    # Initialize candidate count and best-candidate fields at result+0x0c.
    _emit_clear_candidates(asm)

    # Fewer than 80 samples cannot contain the 64+16 correlation window.
    asm.shift(2, -4, 10, logical=True)
    asm.nop(5)
    asm.sub_imm(10, 5, 10)
    asm.nop(5)
    asm.mov_d_to_r(8, 10)
    asm.nop(4)
    asm.tsts_bit(0, 31)
    asm.nop(2)
    asm.br("n3_q3_scan_short", cc="prs0")
    asm.nop(2)

    # a11 = coarse positions to scan = samples/16 - 4.
    asm.shift(2, -4, 11, logical=True)
    asm.nop(5)
    asm.sub_imm(11, 4, 11)
    asm.nop(5)
    asm.mov_r_r(0, 14)
    asm.mov_r_r(1, 15)
    asm.nop(3)
    asm.call_label("sub_n3_q3_decode")
    asm.nop(2)

    _emit_scan_loop(asm, 11, native_input)

    # Convert final aligned start (positions*16) to scanned count and samples.
    asm.nop(3)
    asm.shift(12, -4, 10, logical=True)
    asm.shift(11, 4, 11, logical=True)
    asm.nop(5)
    asm.add_imm(11, 64, 11)
    asm.nop(5)
    asm.br("n3_q3_scan_publish")
    asm.nop(2)

    asm.label("n3_q3_scan_short")
    asm.mov32_d(0, 10)
    asm.nop(5)
    asm.br("n3_q3_scan_publish")
    asm.nop(2)

    asm.label("n3_q3_scan_publish")
    # Ensure the early path publishes samples in a11 and zero scanned/candidates.
    asm.nop(2)
    asm.mov_d_to_r(5, 15)
    asm.nop(3)
    asm.stw(11, 5, post_inc=True)  # samples
    asm.mov32_d(16, 0)
    asm.mov32_d(64, 1)
    asm.nop(5)
    asm.stw(0, 5, post_inc=True)  # grid step
    asm.stw(1, 5, post_inc=True)  # window samples
    asm.stw(14, 5, post_inc=True)  # candidates
    asm.nop(2)
    asm.adds_r(5, 28, 5)
    asm.nop(3)
    asm.stw(10, 5, post_inc=True)  # scanned coarse positions
    asm.nop(3)
    asm.mov32_r(N3_Q3_SCAN_ROUGH_DMEM, "r5")
    asm.nop(3)
    asm.stw(14, 5)
    asm.mov32_d(0, 4)
    asm.mov32_r(N3_Q3_SCAN_MIRROR_DMEM, "r5")
    asm.nop(5)
    asm.stw(4, 5)
    _emit_exact_refine(asm, prefer_train)

    # OP33 reuses the scan with register arguments and a private tuple.
    # Use a branch, since the scan itself calls a one-level decode leaf.
    asm.mov32_r(selector, "r0")
    asm.nop(3)
    asm.ldw(0, 4, post_inc=False)
    asm.nop(5)
    # The only scan before mailbox readiness is the power-on check.
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3_q3_test_after_scan", cc="pr0")
    asm.nop(2)
    asm.sub_imm(4, 33, 4)
    asm.nop(5)
    asm.cmp_eq_zero(4, pr=0)
    asm.nop(2)
    asm.br("n3_q3_window_scan_return", cc="pr0")
    asm.nop(2)
    asm.mov32_d(0, 0)
    asm.br("cmd_done")
    asm.nop(2)
