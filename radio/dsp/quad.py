# SPDX-License-Identifier: GPL-3.0-or-later
"""HT20 four-lane reception. Adapted from N3-Internal-Link-Lab's quad kernel.

Keep two observations all the way through the FFT. The gather step produces
P = w0*z0 + w1*z1 and Q = w2*z2 + w3*z3. The existing sum/difference stage
uses P+Q to find packets and both P+Q and P-Q to demap the payload.

Per 32-bit word let x = I0+j*I1, y = Q0+j*Q1. A radix-four butterfly
gives conj(z0-j*z1) and z0+j*z1. Two complex products reconstruct
w0*z0+w1*z1 without a second materialized input tile. The other 32-bit
word carries lanes 2 and 3. Keep uncombined history across FIR calls.
"""

from __future__ import annotations

import struct

import ceva_asm as ca

from . import cursor, rate
from . import resident as rx

# Extended private state is outside the producer word and all its guards.
WEIGHTS = cursor.BASE + cursor.SIZE
TRAIN = WEIGHTS + 128
SCORES = TRAIN + 128
TAIL = SCORES + 16
COEFS = SCORES + 32
CONFIDENCE = COEFS + 32
assert CONFIDENCE + 32 <= rx.S
COLD = ((1024, 0), (0, 256), (256, 0), (0, -256))  # Q13


def initial_state() -> bytes:
    # Each pair has two coefficients, halved by using Q13 on a Q14 unit.
    plus, minus = [], []
    for (x, y), (u, v) in zip(COLD[::2], COLD[1::2]):
        plus.extend((x - v, y + u))
        minus.extend((x + v, y - u))
    rows = bytearray(128)
    for lane in range(4):
        struct.pack_into("<I", rows, 40 * lane, 1 << 24)
    return (
        bytes(cursor.SIZE)
        + struct.pack("<4h", *plus) * 8
        + struct.pack("<4h", *minus) * 8
        + bytes(rows)
        + bytes(CONFIDENCE + 32 - SCORES)
    )


def seed_fixture(data: bytearray, source: list[tuple[int, int]]) -> None:
    """The independently checked Q3 words occupy raw lanes 2 and 3."""
    for i, (x, y) in enumerate(source):
        u, v, s, t = struct.unpack_from("<4b", data, 8 * i + 4)
        # 8*z0 + 2j*z1 + 2*z2 - 2j*z3. Solve for the two signed bytes of
        # z0 and use z1 for the residual instead of overwriting check data.
        a, b = x - 2 * (u + t), y - 2 * (v - s)
        real, imag = a // 8, b // 8
        assert not (a & 1 or b & 1)
        struct.pack_into("<4b", data, i * 8, real, imag, (b % 8) // 2, -(a % 8) // 2)


def setup(a: ca.CevaAsm) -> None:
    for index, shift in enumerate((8, -8, -2, 6)):
        a.vmovi(shift, index)
    a.mov32_r(WEIGHTS, "r4")
    a.vlbf(3, "vps0")


def gather(a: ca.CevaAsm) -> None:
    # One 16-row input column group per hardware-loop iteration.
    # Issue the first seven byte-unpack operations with the two loads
    # for the next row. A load writes back before the next issue packet.
    shifts = [ca.enc_vb_vshiftw(i, 0, 12 + i, logical=True) for i in range(4)]
    shifts += [ca.enc_vb_vshiftw(i, 1, i) for i in range(4)]
    for r in range(8):
        mode = "s1" if r != 7 else "s2"
        row = [ca.enc_vlddw(0, r, mode=mode, unit=0, vu=0), ca.enc_vlddw(1, r, mode=mode, unit=1, vu=1)]
        if r:
            row.insert(0, shifts[r - 1])
        a.pkt(*row)
    a.emit(shifts[-1])
    for i in range(4):
        a.vshiftw(12 + i, 2, 12 + i)
    for i in range(4):
        a.vshiftw(i, 3, i, logical=True)
    for base in (0, 2, 4, 6):
        temp = 12 + base % 4
        for i in range(2):
            a.vswasw(temp + i, base + i, base + i, 10 + i)
        products = [ca.enc_va_vmpyxp(8, base + i, base + i) for i in range(2)]
        products += [ca.enc_va_vmpyxp(10 + i, 9, 10 + i, conj=False) for i in range(2)]
        if base < 4:
            # Reuse the two consumed temporaries for the next four IQ
            # lanes. VA works on the previous pair while VB unpacks.
            # Do not overwrite vi10/11 until both sums have finished.
            j = base + 4
            shifts = [ca.enc_vb_vshiftw(j + i, 0, temp + i, logical=True) for i in range(2)]
            shifts += [ca.enc_vb_vshiftw(j + i, 1, j + i) for i in range(2)]
            shifts += [ca.enc_vb_vshiftw(temp + i, 2, temp + i) for i in range(2)]
            shifts += [ca.enc_vb_vshiftw(j + i, 3, j + i, logical=True) for i in range(2)]
            a.emit(shifts[0])
            for op, shift in zip(products, shifts[1:5]):
                a.pkt(op, shift)
            for shift in shifts[5:]:
                a.emit(shift)
        else:
            a.nop(1)
            for op in products:
                a.emit(op)
            a.nop(3)
        for i in range(2):
            a.vadd16(base + i, 10 + i, base + i)
    a.nop(1)


# The leading part of a 100 us block may still be idle noise when a
# packet begins near the boundary. Spread the probes over the last 25 us.
# Both forward (power) and reverse (cross) passes use the same instants.
PAIRS = 32
TRAINING = rate.INPUT // 4
START = rate.RAW + (rate.INPUT - TRAINING) * 8
STRIDE = TRAINING // PAIRS
assert STRIDE * PAIRS == TRAINING
assert PAIRS == 32  # fixed-point gain thresholds below
assert START - STRIDE * 4 >= rate.RAW  # unused prefetch after the last MAC
assert PAIRS * 4 * 128**2 < 1 << 23  # correlation cannot reach the diagonal tag
# A Q13 unit sees signed IQ8 scaled by 64. The worst low-level boost,
# three diagonal rotations and four product roundings fit a signed lane.
assert (14336 + 3 * (2896 * 2)) * (128 * 64) // 8192 + 4 < 32768


def _extract(a: ca.CevaAsm, lanes: tuple[int, ...]) -> None:
    # Move signed bytes to the high halfwords. Once these six shifts
    # have consumed a0:a1 the next sample can load while the current
    # pairs are being sign-extended and accumulated.
    for n, lane in enumerate(lanes):
        a.shift(lane // 2, 8 if lane % 2 else 24, 2 * n + 2)
        a.shift(lane // 2, -8 if lane % 2 else 16, 2 * n + 3)
    a.ld2dw(0, 0, mode="s0")
    for n, lane in enumerate(lanes):
        a.shift(2 * n + 2, -8, 2 * n + 2)
        if not lane % 2:
            a.shift(2 * n + 3, -8, 2 * n + 3)
    a.nop(4)


def _cross(a: ca.CevaAsm, ref: int, first: int, second: int) -> None:
    """Two independent off-diagonal entries per pass, each in signed int32."""
    # Walk backwards so the final unused prefetch stays in this tile.
    a.mov32_r(rate.RAW + rate.INPUT * 8 - STRIDE * 4, 0)
    a.mov32_r(-STRIDE * 8, "s0")
    a.mov32_d(PAIRS - 1, 4)
    for reg in range(8, 16):
        a.mov32_d(0, reg)
    a.ld2dw(0, 0, mode="s0")
    a.mov_lci0(4)
    a.nop(3)
    end = f"quad_corr_{ref}"
    a.bkrep(end)
    _extract(a, (ref, first, second))
    for i in (0, 1):
        x, y, acc = 4 + 2 * i, 5 + 2 * i, 8 + 4 * i
        a.pkt(ca.enc_mac(2, True, x, True, acc), ca.enc_mac(3, True, y, True, acc + 1, unit=1))
        if i:
            a.label(end)
        a.pkt(ca.enc_mac(3, True, x, True, acc + 2), ca.enc_mac(2, True, y, True, acc + 3, unit=1))
    a.nop(5)
    for i, lane in enumerate((first, second)):
        acc = 8 + 4 * i
        a.add(acc, acc + 1, 4)
        a.sub(acc + 2, acc + 3, 5)
        a.mov32_r(TRAIN + 32 * ref + 8 * lane, 0)
        a.mov32_r(TRAIN + 32 * lane + 8 * ref, 1)
        a.nop(3)
        a.st2dw(4, 0)
        a.neg(5, 5)
        a.nop(5)
        a.st2dw(4, 1)
    a.nop(2)


def _power(a: ca.CevaAsm) -> None:
    """Find the four energies at exactly the same instants as the correlations."""
    a.mov32_r(CONFIDENCE, 3)
    a.mov32_r(START + STRIDE * 4, 0)
    a.mov32_r(STRIDE * 8, "s0")
    a.mov32_d(PAIRS - 1, 4)
    for reg in range(8, 16):
        a.mov32_d(0, reg)
    a.mov_lci0(4)
    # Invalidate evidence from the previous packet, even on silence.
    a.stw(8, 3)
    a.nop(2)
    a.bkrep("quad_powers_end")
    a.ld2dw(0, 0, mode="s0")
    a.nop(5)
    for src, bits, dst in (
        (1, -8, 7),
        (0, -8, 3),
        (1, 8, 6),
        (0, 8, 2),
        (1, 16, 5),
        (1, 24, 4),
        (0, 16, 1),
        (0, 24, 0),
    ):
        a.shift(src, bits, dst)
    for reg in (6, 2, 5, 4, 1, 0):
        a.shift(reg, -8, reg)
    a.nop(2)
    for reg in (6, 2, 4, 0):
        if reg == 0:
            a.label("quad_powers_end")
        a.pkt(
            ca.enc_mac(reg, True, reg, True, 8 + reg),
            ca.enc_mac(reg + 1, True, reg + 1, True, 9 + reg, unit=1),
        )
    a.nop(5)
    for i in range(4):
        a.add(8 + 2 * i, 9 + 2 * i, 4 + i)
    a.mov32_r(SCORES, 0)
    a.nop(4)
    a.st2dw(4, 0)
    a.st2dw(6, 0)
    a.nop(3)


def _anchor(a: ca.CevaAsm) -> None:
    # Absolute row sum of off-diagonal correlations is evidence shared
    # by other antennas. Penalize uncorrelated power. Keep an energy floor
    # so a lone clear antenna can still win with zero cross-correlation.
    # Score_i = max(E_i / 4, sum_j!=i |C_ij|_1 - E_i / 2).
    a.mov32_r(TRAIN, 0)
    a.mov32_r(SCORES, 1)
    a.mov32_d(TRAIN, 11)
    a.mov32_d(-1, 12)
    a.mov32_d(0, 13)
    a.label("quad_rank")
    for i in range(4):
        a.ld2dw(0, 2 * i)
    a.ldw(1, 8, post_inc=True)
    a.mov32_d(1 << 24, 9)  # remove the diagonal sentinel
    a.nop(1)
    for i in range(8):
        a.abs(i, i)
    a.add(8, 13, 13)
    a.shift(8, -1, 10)
    for i in range(4):
        a.add(2 * i, 2 * i + 1, i)
    a.shift(8, -2, 4)
    a.add(9, 10, 9)
    a.nop(3)
    a.add(0, 1, 0)
    a.add(2, 3, 1)
    a.nop(5)
    a.add(0, 1, 0)
    a.nop(5)
    a.sub(0, 9, 0)
    a.nop(5)
    a.sub(4, 0, 2)
    a.nop(5)
    rx._negative(a, 2, "quad_compare")
    a.mov_a_to_a(0, 4)
    a.nop(5)
    a.label("quad_compare")
    a.sub(12, 0, 2)
    a.nop(5)
    rx._negative(a, 2, "quad_replace")
    rx._go(a, "quad_next")
    a.label("quad_replace")
    a.mov_a_to_a(14, 8)
    a.mov_a_to_a(15, 11)
    a.mov_a_to_a(12, 0)
    a.label("quad_next")
    a.add_imm(11, 32, 11)
    a.mov32_d(TRAIN + 128, 9)
    a.nop(5)
    a.sub(11, 9, 2)
    a.nop(5)
    rx._negative(a, 2, "quad_rank")
    a.mov_d_to_r(0, 15)
    # Only extend a match with score > ceil(3*E/4). The E/4 fallback
    # and noisy near-ties may choose this tile but cannot hold the next.
    a.shift(14, -2, 4)
    a.nop(5)
    a.sub(14, 4, 4)
    a.nop(5)
    a.sub(12, 4, 4)
    a.nop(5)
    rx._negative(a, 4, "quad_low_corr")
    rx._store(a, CONFIDENCE, 4)
    a.label("quad_low_corr")


def _phase(a: ca.CevaAsm) -> None:
    """a4+j*a5 to nearest octant, radius 4096. Return a6+j*a7 and L1 norm a10."""
    a.label("quad_phase")
    a.abs(4, 8)
    a.abs(5, 9)
    a.nop(5)
    a.add(8, 9, 10)
    a.sub(8, 9, 11)
    a.nop(5)
    rx._negative(a, 11, "quad_y")
    for vertical in (False, True):
        if vertical:
            a.label("quad_y")
        major, minor = (9, 8) if vertical else (8, 9)
        a.shift(major, -1, 11)
        a.shift(major, -3, 12)
        a.nop(5)
        a.sub(11, 12, 11)
        a.nop(5)
        a.sub(11, minor, 11)
        a.nop(5)
        rx._negative(a, 11, "quad_diag")
        rx._negative(a, 5 if vertical else 4, "quad_down" if vertical else "quad_left")
        rx._go(a, "quad_up" if vertical else "quad_right")
    a.label("quad_diag")
    rx._negative(a, 4, "quad_west")
    rx._negative(a, 5, "quad_se")
    rx._go(a, "quad_ne")
    a.label("quad_west")
    rx._negative(a, 5, "quad_sw")
    rx._go(a, "quad_nw")
    for label, x, y in (
        ("right", 4096, 0),
        ("left", -4096, 0),
        ("up", 0, 4096),
        ("down", 0, -4096),
        ("ne", 2896, 2896),
        ("se", 2896, -2896),
        ("nw", -2896, 2896),
        ("sw", -2896, -2896),
    ):
        a.label("quad_" + label)
        a.mov32_d(x, 6)
        a.mov32_d(y, 7)
        a.ret()
        a.nop(2)


def _weight(a: ca.CevaAsm) -> None:
    # The sentinel selects the reference, normally unity in Q13.
    # The other three have nonzero gains of 1/2, 1/4 or 1/8 before
    # common gain control. Use the same shift for both projections.
    a.mov32_r(COEFS, 1)
    a.mov32_r(SCORES, 3)
    a.mov32_d(4, 15)
    a.nop(5)
    a.label("quad_lane")
    a.ld2dw(0, 4)
    a.nop(5)
    a.call_label("quad_phase")
    a.nop(2)
    a.ldw(3, 12, post_inc=True)
    a.mov32_d(1 << 23, 11)
    a.nop(5)
    a.sub(10, 11, 11)
    a.nop(5)
    rx._negative(a, 11, "quad_relative")
    # At the bottom of the IQ8 range the ordinary anchor leaves fewer
    # than three quantization steps. Apply the extra headroom only when
    # the total over the four branches is below eight RMS counts.
    a.shift(13, -11, 11, logical=True)
    a.mov32_d(14336, 6)
    a.nop(5)
    rx._zero(a, 11, "quad_store")
    a.mov32_d(8192, 6)
    a.nop(5)
    rx._go(a, "quad_store")
    a.label("quad_relative")
    # A noisy follower can have more power than the coherent anchor.
    # Base the contribution on correlation relative to the larger energy.
    a.sub(14, 12, 11)
    a.add(14, 12, 12)
    a.nop(4)
    a.abs(11, 11)
    a.nop(5)
    a.add(11, 12, 12)
    a.nop(5)
    for shift in (2, 3):
        a.shift(12, -shift, 11)
        a.nop(5)
        a.sub(10, 11, 11)
        a.nop(5)
        rx._negative(a, 11, f"quad_reduce_{shift}")
        rx._go(a, "quad_store")
        a.label(f"quad_reduce_{shift}")
        a.shift(6, -1, 6)
        a.shift(7, -1, 7)
        a.nop(5)
    a.label("quad_store")
    # Divide all gains by two at each factor of four in summed power.
    # The first threshold is 32 probes times 512 IQ8 counts squared.
    a.shift(13, -14, 11, logical=True)
    a.nop(5)
    a.label("quad_scale")
    rx._zero(a, 11, "quad_normalized")
    a.shift(6, -1, 6)
    a.shift(7, -1, 7)
    a.shift(11, -2, 11, logical=True)
    a.nop(3)
    rx._go(a, "quad_scale")
    a.label("quad_normalized")
    a.st2dw(6, 1)
    a.sub_imm(15, 1, 15)
    a.nop(5)
    rx._zero(a, 15, "quad_scored")
    rx._go(a, "quad_lane")
    a.label("quad_scored")


def _publish(a: ca.CevaAsm) -> None:
    a.label("quad_publish")
    a.mov32_r(COEFS, 0)
    a.mov32_r(WEIGHTS, 1)
    a.nop(3)
    for i in range(4):
        a.ld2dw(0, 2 * i)
    a.nop(5)
    for base in (0, 4):
        a.sub(base, base + 3, base + 8)
        a.add(base + 1, base + 2, base + 9)
        a.add(base, base + 3, base + 10)
        a.sub(base + 1, base + 2, base + 11)
    a.nop(5)
    for i in range(8, 16):
        a.shift(i, 16, i)
    for i in range(8, 16, 2):
        a.shift(i, -16, i, logical=True)
    a.nop(5)
    for i in range(8, 16, 2):
        a.bor(i + 1, i)
    a.nop(5)
    a.mov32_d(0, 4)
    a.nop(5)
    for i, src in enumerate((8, 12, 10, 14)):
        a.add(src, 4, i)
    a.nop(5)
    for reg in (0, 2):
        for _ in range(8):
            a.st2dw(reg, 1)
    a.nop(3)


def _guard_preamble(a: ca.CevaAsm) -> None:
    # OP33 cannot latch a preamble split across tiles. Freeze the
    # response only if the last tile had appreciable signal a short
    # distance before the boundary. A few noisy samples in the FIR halo
    # must not prevent the new packet from training on all four lanes.
    rx._load(a, CONFIDENCE, 4)
    rx._zero(a, 4, "quad_power")
    # Only the next tile can contain the remainder of this training
    # sequence. A confirmed packet has its own ST_ACTIVE hold.
    rx._set(a, CONFIDENCE, 0)
    a.mov32_r(TAIL, 0)
    a.mov32_d(0xF8F8F8F8, 12)
    a.nop(4)
    a.ld2dw(0, 0)
    a.ld2dw(0, 2)
    a.nop(5)
    for i in range(4):
        a.shift(i, 1, i + 4)
    a.nop(2)
    for i in range(4):
        a.bxor(i, i + 4)
    a.nop(4)
    a.bor(4, 5)
    a.bor(6, 7)
    a.nop(5)
    a.bor(5, 7)
    a.nop(5)
    a.band(12, 7)
    a.nop(5)
    rx._require_zero(a, 7, "quad_hold")
    a.label("quad_power")


def select(a: ca.CevaAsm) -> None:
    a.label("quad_begin")
    rx._load(a, rx.MODE, 4)
    a.sub_imm(4, rate.GAP, 4)
    a.nop(5)
    rx._zero(a, 4, "quad_power")
    rx._load(a, rx.WIN_STATE + rx.window.ST_ACTIVE, 4)
    rx._zero(a, 4, "quad_estimate")
    a.label("quad_hold")
    rx._go(a, "quad_end")
    _phase(a)
    a.label("quad_estimate")
    _guard_preamble(a)
    _power(a)
    # Do not fit a new set of phases to the idle noise floor. The cold
    # seed is a valid four-lane combination until signal is measurable.
    a.add(4, 5, 8)
    a.add(6, 7, 9)
    a.mov32_d(PAIRS * 8, 10)
    a.nop(5)
    a.add(8, 9, 8)
    a.nop(5)
    a.sub(8, 10, 8)
    a.nop(5)
    rx._negative(a, 8, "quad_hold")
    _cross(a, 0, 1, 2)
    _cross(a, 3, 0, 1)
    _cross(a, 2, 1, 3)
    _anchor(a)
    _weight(a)
    _publish(a)
    a.label("quad_end")
    # Preserve two raw IQ8 records before the FIR reuses this memory.
    # A GAP ignores the old observation even if ST_ACTIVE was still set.
    # 160 short-training samples at 20 MHz span 245.76 native records.
    # Sample just before that point to preserve the long-training phase.
    a.mov32_r(rate.RAW + (rate.INPUT - 248) * 8, 0)
    a.mov32_r(TAIL, 1)
    a.nop(3)
    a.ld2dw(0, 0)
    a.ld2dw(0, 2)
    a.nop(5)
    a.st2dw(0, 1)
    a.st2dw(2, 1)
    a.nop(2)


def verify(words: list[int], labels: dict[str, int]) -> None:
    """Exercise the assembled HT20 selector and both beams, on the host only."""
    import ceva_sim

    sim = ceva_sim.CevaSim(words, base_addr=0x2C0, strict_timing=True)
    sim.modg = 0x1B
    sim.load_bytes(cursor.BASE, initial_state())

    def execute(mode: int, active: bool = False) -> bytes:
        sim.write_u32(rx.MODE, mode)
        sim.write_u32(rx.WIN_STATE + rx.window.ST_ACTIVE, int(active))
        sim.run(labels["quad_begin"], stop_at={labels["n3_mrc_filter"]}, max_packets=sim.pkt + 13000)
        assert not sim.hazards
        return sim.dump_bytes(WEIGHTS, 128)

    def run(iq: tuple[int, ...], mode: int = rate.GAP, active: bool = False) -> bytes:
        sim.load_bytes(rate.RAW - 32, struct.pack("<8b", *iq) * (rate.INPUT + 4))
        return execute(mode, active)

    def beams(u: int, v: int) -> None:
        for address, value in ((rate.TRANS, u), (rate.MRC_TRANS, v)):
            expected = struct.pack("<hh", value, 0) * (rate.COLUMNS * 16)
            assert sim.dump_bytes(address, len(expected)) == expected

    # Every individual RF path must reach both outputs with the expected sign.
    for lane in range(4):
        iq = tuple(16 if i == 2 * lane else 0 for i in range(8))
        run(iq)
        assert sim.read_u32(SCORES + 4 * lane) == PAIRS * 16**2
        beams(1024, 1024 if lane < 2 else -1024)

    # Alternating signs and quadrature would cancel without phase correction.
    # P = 768 + 320, Q = 288 + 80. Exercise both coefficient vectors.
    aligned = run((24, 0, 0, 20, -18, 0, 0, -10))
    beams(1456, 720)
    quiet = (0,) * 8
    weak = (0, 0, 0, 0, 0, 0, 4, 0)
    assert run(weak, rate.STEP) == aligned  # split training
    assert run(weak, rate.STEP, active=True) == aligned
    assert run(quiet, rate.STEP) == aligned  # avoid adapting to silence
    assert run(weak, rate.STEP) != aligned
    beams(448, -448)
    # Repeated strong tails must not renew the split-preamble allowance.
    # A tracked packet still holds its beams until it finishes.
    assert run((24, 0, 0, 20, -18, 0, 0, -10)) == aligned
    assert run(weak, rate.STEP) == aligned
    for _ in range(3):
        assert run(weak, rate.STEP, active=True) == aligned
    assert run(weak, rate.STEP) != aligned
    beams(448, -448)
    # A score below the new threshold must not take a lock on the next preamble.
    run((12, 0, 12, 0, 0, 0, 0, 0))
    assert sim.read_u32(CONFIDENCE) == 0
    run(weak, rate.STEP)
    beams(448, -448)

    # Discontinuity overrides stale packet state and a strong tail.
    run((-128, 127) * 4)
    run(weak, rate.GAP, active=True)
    beams(448, -448)

    # One much louder, unrelated signal cannot set the phase for three
    # coherent antennas. Make the samples outside the probe range different
    # so a stride, start, sign or endianness error fails this check.
    tile = bytearray(b"\x7f" * (rate.INPUT * 8))
    training = []
    for i in range(PAIRS):
        z = (44 if i % 2 else -44, 25, 25j, -25)
        training.append(z)
        struct.pack_into(
            "<8b",
            tile,
            START - rate.RAW + STRIDE * (8 * i + 4),
            *(int(x) for c in z for x in (c.real, c.imag)),
        )
    sim.load_bytes(rate.RAW, tile)
    execute(rate.GAP)
    for j in range(4):
        for k in range(4):
            c = sum(row[j] * row[k].conjugate() for row in training)
            if j == k:
                assert sim.read_u32(SCORES + j * 4) == c.real
            else:
                got = struct.unpack("<ii", sim.dump_bytes(TRAIN + j * 32 + k * 8, 8))
                assert complex(*got) == c
    coeffs = struct.unpack("<8i", sim.dump_bytes(COEFS, 32))
    assert coeffs == (256, 0, 2048, 0, 0, -1024, -1024, 0)
    # One independent loud lane must not freeze an energy-only fallback.
    run((44, 0, 0, 0, 0, 0, 0, 0))
    run(weak, rate.STEP)
    beams(448, -448)
