# SPDX-License-Identifier: GPL-3.0-or-later
"""DMEM allocation, state record accessors and immutable tables shared by the PHY stages."""

from __future__ import annotations

import math
import struct

import ceva_asm as ca
import dsp_kernels as kern

from . import fft as fft64
from . import ldpc_fast, scan, soft, window
from .profiles import (
    HEADER_SAMPLES,
    LONG,
    PROFILES,
)

OP_N3_Q3_PHY = 34
# PixelPilot defaults. WFB packs the 24-bit link ID and radio port in
# network order into both MACs. CEVA loads these bytes as little-endian.
WFB_CHANNEL = (7669206 << 8).to_bytes(4, "big")

RPC_MBOX_A0_ADDR = 0x00000108
RPC_MBOX_A1_ADDR = 0x0000010C
RPC_MBOX_A2_ADDR = 0x00000110
RPC_MBOX_A3_ADDR = 0x00000114
RPC_MBOX_A4_ADDR = 0x00000118

N3_PHY_FRAME_DMEM = window.N3_Q3_WINDOW_DMEM
N3_PHY_FRAME_SAMPLES = window.N3_Q3_FRAME_SAMPLES
# Select the input scale once per packet, with the same choice for the
# header and OP34 snapshot. This power threshold is independent of the
# STF, HT-SIG, parity and FCS gates. Keep Q3 gain on faint signals.
DETAIL_MIN_SCORE = 1 << 19
# On faint packets the 128-unit step discards much of the HT-LTF and
# payload. Keep the same four-bit cache format, with a 64-unit step.
FAINT_SCORE_LIMIT = 1 << 16
assert 0 < FAINT_SCORE_LIMIT < DETAIL_MIN_SCORE

# Keep signed LLRs in CEVA's native 32-bit lanes, outside the capture
# scratch and the compact active-edge min-sum workspace.
N3_PHY_SOFT_DMEM = 0x00048000
N3_PHY_SOFT_LANES = 196 * 104
N3_PHY_SOFT_END = N3_PHY_SOFT_DMEM + N3_PHY_SOFT_LANES * 4
assert ldpc_fast.N3F_WORK_END <= N3_PHY_SOFT_DMEM
# Each Alamouti pair consumes 160 samples before it writes 208 LLRs.
# End-align the two buffers. Even at the last pair, every store lands in
# the already consumed prefix. This also leaves the CEVA stack untouched.
N3_PHY_IQ_DMEM = N3_PHY_SOFT_END - N3_PHY_FRAME_SAMPLES * 4
assert N3_PHY_IQ_DMEM >= N3_PHY_SOFT_DMEM
assert all(N3_PHY_SOFT_DMEM + 4 * 208 * k <= N3_PHY_IQ_DMEM + 4 * (800 + 160 * k) for k in range(99))
# The next word overwrites the previous word's shortened suffix. The
# last word's padding must fit below the OP32 decoded-IQ scratch.
N3_PHY_DECODED_DMEM = 0x0005C000
# Leave room for a full last group of 128 decisions below the PHY state.
# The original RPC build keeps its decoded bits at the original address.
RESIDENT_DECODED = N3_PHY_DECODED_DMEM - 16 * 4
assert N3_PHY_SOFT_END <= RESIDENT_DECODED
N3_PHY_DECODED_BITS = 10184
assert N3_PHY_SOFT_END <= N3_PHY_DECODED_DMEM
assert all(
    N3_PHY_DECODED_DMEM + 4 * (16 + p.length * 8 + 12 * p.z - p.layout()[-1][0]) <= 0x66000 for p in PROFILES
)

# No persistent state may overlap OP31's 0x6c000..0x6dfff output or
# OP32's acquisition scratch, even for the maximum block size.
N3_PHY_FFT0_DMEM = 0x0006B800
N3_PHY_FFT1_DMEM = 0x0006B900
N3_PHY_H0_DMEM = 0x0006BA00
N3_PHY_H1_DMEM = 0x0006BB00
N3_PHY_PAIR0_DMEM = 0x0006BC00
N3_PHY_PAIR1_DMEM = 0x0006BD00
N3_PHY_RECOVER_DMEM = 0x00066400
N3_PHY_RECOVER_BYTES = 4 * 64 * 4
N3_PHY_NCO_DMEM = 0x00066100
N3_PHY_PILOT_EXPECT_DMEM = 0x00066200
N3_PHY_PILOT_EXPECT_BYTES = 4 * 4 * 4
N3_PHY_STATE_DMEM = 0x00066000
assert N3_PHY_RECOVER_DMEM + N3_PHY_RECOVER_BYTES <= scan.N3_Q3_SCAN_DECODED_DMEM

# Result page is inside the boot-cleared 0x6f800..0x70000 page.
N3_PHY_RESULT_DMEM = 0x0006F980
N3_PHY_RESULT_BYTES = 0x680
N3_PHY_RESULT_MAGIC = 0x34513253  # little-endian "S2Q4"
N3_PHY_PENDING_MAGIC = 0x50513253  # little-endian "S2QP"
PHY_START = 1
PHY_RESUME = 2
PHY_REPLACE = 3
PHASE_PAIRS = 1
PHASE_CODEWORD = 2
PHASE_ITERATION = 3
PHASE_PACK = 4
PHASE_CRC = 5
PAIRS_PER_SLICE = 8
assert PAIRS_PER_SLICE & (PAIRS_PER_SLICE - 1) == 0
MAX_WORD_METRICS = max(sum(word) for profile in PROFILES for word in profile.layout())
N3_PHY_RESULT_MPDU_OFS = 0x40
N3_PHY_RESULT_MPDU_MAX = 1271
_PADDED_MPDU = (N3_PHY_RESULT_MPDU_MAX + 15) & ~15
assert RESIDENT_DECODED + 4 * (16 + 8 * _PADDED_MPDU) <= N3_PHY_STATE_DMEM
assert N3_PHY_RESULT_MPDU_OFS + _PADDED_MPDU <= N3_PHY_RESULT_BYTES
N3_PHY_STATUS_LDPC_FAILED = 2
N3_PHY_STATUS_COMPLETE = 3

RS_STATUS = 0x04
RS_FLAGS = 0x08
RS_CFO_Q29 = 0x0C
RS_CFO_C16 = 0x10
RS_COARSE_Q29 = 0x14
RS_FINE_Q29 = 0x18
RS_LENGTH = 0x1C
RS_FCS_CALC = 0x20
RS_FCS_SUPPLIED = 0x24
RS_FCS_OK = 0x28
RS_LDPC_CW = 0x2C
RS_WFB_STATUS = 0x30
RS_HT_SIG_CRC = 0x34
RS_SYMBOLS = 0x38
RS_PHASE = 0x3C

ST_CFO_COARSE = 0x00
ST_CFO_FINE = 0x04
ST_CFO_Q29 = 0x08
ST_CFO_C16 = 0x0C
ST_PILOT_PHASE = 0x10
ST_LEGACY_INDEX = 0x14
ST_SOFT_POS = 0x18
ST_BITPOS = 0x20
ST_CRC = 0x24
ST_TMP = 0x28
ST_SYMBOL = 0x2C
ST_PAIR = 0x30
ST_WORK0 = 0x34
ST_WORK1 = 0x38
ST_DESC = 0x3C
ST_OUTWORD = 0x40
ST_OUTMASK = 0x44
ST_OUTPTR = 0x48
ST_TAIL = 0x4C
ST_CW = 0x50
ST_LENGTH = 0x54
ST_PAIRS = 0x58
ST_WORDS = 0x5C
ST_SAMPLES = 0x60
ST_PACK_COUNT = 0x64
ST_CRC_COUNT = 0x68
ST_Z54 = 0x6C
ST_INFO = 0x70
ST_FOLLOW = 0x74
ST_SHR_EXTRA = 0x78
ST_OTHER_EXTRA = 0x7C
ST_REPEATED = 0x80
ST_LLR_PTR = 0x84
ST_DECODE_PTR = 0x88
ST_BYTES = 0x8C
# Overwritten on the first codeword before combining repeated bits.
# Keep the previous public statistics intact until this job completes.
LLR_METRICS = N3_PHY_STATE_DMEM + ST_BYTES
assert LLR_METRICS + 12 <= N3_PHY_NCO_DMEM

# Constants are appended to the existing N3 HT20 DMEM blob.
N3_PHY_CONST_BASE = 0x00015300
N3_PHY_ATAN_LUT = N3_PHY_CONST_BASE + 0x000
N3_PHY_LEGACY_POL = N3_PHY_CONST_BASE + 0x060
N3_PHY_PILOT0 = N3_PHY_CONST_BASE + 0x260
N3_PHY_PILOT1 = N3_PHY_CONST_BASE + 0x2A0
N3_PHY_PILOT_BINS = N3_PHY_CONST_BASE + 0x2E0
N3_PHY_DATA_BINS = N3_PHY_CONST_BASE + 0x300
# The lower three slices occupy the gap after the longest OP33 frame.
N3_PHY_CRC_SLICES = 0x00012200
assert N3_PHY_FRAME_DMEM + 4 * N3_PHY_FRAME_SAMPLES <= N3_PHY_CRC_SLICES
N3_PHY_PACK_WEIGHTS = N3_PHY_CRC_SLICES + 3 * 1024
N3_PHY_WORD_DESC = N3_PHY_PACK_WEIGHTS + 128
assert N3_PHY_WORD_DESC + 128 * 8 <= N3_PHY_CONST_BASE - 0x1300
N3_PHY_CRC_TABLE = 0x000156E0
N3_PHY_DESC_TABLE = N3_PHY_CRC_TABLE + 256 * 4
N3_PHY_INV_MAG = N3_PHY_DESC_TABLE + 128 * 4
N3_PHY_CONST_END = N3_PHY_INV_MAG + 513 * 4
assert (N3_PHY_CONST_END + 31) & ~31 <= kern.CLEAN_DMEM_TBL_BASE

PI_Q29 = 1_686_629_713
HALF_PI_Q29 = 843_314_857
FULL_CIRCLE_Q28 = 1_686_629_712
HALF_CIRCLE_Q28 = 843_314_856
N3_CONST_DMEM = 0x00014000

ATAN_LUT = (
    421_657_428,
    248_918_915,
    131_521_918,
    66_762_579,
    33_510_843,
    16_771_758,
    8_387_925,
    4_194_219,
    2_097_141,
    1_048_575,
    524_288,
    262_144,
    131_072,
    65_536,
    32_768,
    16_384,
    8_192,
    4_096,
    2_048,
    1_024,
    512,
    256,
    128,
    64,
)

HT_LTF_64 = (
    0,
    1,
    -1,
    -1,
    1,
    1,
    -1,
    1,
    -1,
    1,
    -1,
    -1,
    -1,
    -1,
    -1,
    1,
    1,
    -1,
    -1,
    1,
    -1,
    1,
    -1,
    1,
    1,
    1,
    1,
    -1,
    -1,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    1,
    1,
    1,
    1,
    -1,
    -1,
    1,
    1,
    -1,
    1,
    -1,
    1,
    1,
    1,
    1,
    1,
    1,
    -1,
    -1,
    1,
    1,
    -1,
    1,
    -1,
    1,
    1,
    1,
    1,
)

LEGACY_POLARITY = (
    1,
    1,
    1,
    1,
    0,
    0,
    0,
    1,
    0,
    0,
    0,
    0,
    1,
    1,
    0,
    1,
    0,
    0,
    1,
    1,
    0,
    1,
    1,
    0,
    1,
    1,
    1,
    1,
    1,
    1,
    0,
    1,
    1,
    1,
    0,
    1,
    1,
    0,
    0,
    1,
    1,
    1,
    0,
    1,
    0,
    0,
    0,
    1,
    0,
    1,
    0,
    0,
    1,
    0,
    0,
    1,
    1,
    1,
    1,
    1,
    0,
    0,
    1,
    1,
    0,
    0,
    1,
    0,
    1,
    0,
    1,
    1,
    0,
    0,
    0,
    1,
    1,
    0,
    0,
    0,
    0,
    1,
    0,
    0,
    1,
    0,
    1,
    1,
    1,
    1,
    0,
    1,
    0,
    1,
    0,
    1,
    0,
    0,
    0,
    0,
    0,
    1,
    0,
    1,
    1,
    0,
    1,
    0,
    1,
    1,
    1,
    0,
    0,
    1,
    0,
    0,
    0,
    1,
    1,
    1,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
)

PILOT_BASE_0 = (1, 1, -1, -1)
PILOT_BASE_1 = (1, -1, -1, 1)
PILOT_BINS = (43, 57, 7, 21)  # subcarriers -21, -7, +7, +21
DATA_BINS = tuple(
    (sc if sc >= 0 else 64 + sc) for sc in range(-28, 29) if sc != 0 and sc not in (-21, -7, 7, 21)
)
assert len(DATA_BINS) == 52


def _crc_table() -> list[int]:
    crc_table = []
    for value in range(256):
        crc = value
        for _ in range(8):
            crc = (crc >> 1) ^ (0xEDB88320 if crc & 1 else 0)
        crc_table.append(crc & 0xFFFFFFFF)
    return crc_table


def _feedback(state: int, bits: int) -> tuple[int, int]:
    mask = 0
    for bit_index in range(bits):
        feedback = ((state >> 6) ^ (state >> 3)) & 1
        mask |= feedback << bit_index
        state = ((state << 1) | feedback) & 0x7F
    return mask, state


def build_word_tables() -> bytes:
    """CRC slices, pack weights, LFSR transitions and HT-SIG soft masks."""
    base = _crc_table()
    previous = base
    slices = []
    for _ in range(3):
        previous = [base[v & 0xFF] ^ (v >> 8) for v in previous]
        slices.append(struct.pack("<256I", *previous))
    blob = bytearray(b"".join(reversed(slices)))
    blob.extend(struct.pack("<32I", *(1 << i for i in range(32))))
    for initial in range(128):
        mask, following = _feedback(initial, 32)
        blob.extend(struct.pack("<II", mask, N3_PHY_WORD_DESC + 8 * following))
    assert N3_PHY_CRC_SLICES + len(blob) == N3_PHY_WORD_DESC + 128 * 8 == soft.DESCRIPTORS
    blob.extend(soft.build_tables())
    assert N3_PHY_CRC_SLICES + len(blob) <= N3_CONST_DMEM
    return bytes(blob)


def build_phy_const_blob() -> bytes:
    """Build the appended DMEM constants for the fixed-profile Q3 PHY."""
    blob = bytearray(N3_PHY_CONST_END - N3_PHY_CONST_BASE)
    struct.pack_into("<24i", blob, N3_PHY_ATAN_LUT - N3_PHY_CONST_BASE, *ATAN_LUT)
    polarity = [1 if bit else -1 for bit in LEGACY_POLARITY]
    # L-SIG and HT-SIG consume the first three polarities. The low
    # 31 bits point into one of the four channel-dependent templates.
    schedule = [
        (N3_PHY_PILOT_EXPECT_DMEM + 16 * (i % 4)) | (int(polarity[(i + 3) % 127] < 0) << 31)
        for i in range(LONG.symbols)
    ]
    assert N3_PHY_LEGACY_POL + 4 * len(schedule) <= N3_PHY_CRC_TABLE
    struct.pack_into(f"<{len(schedule)}I", blob, N3_PHY_LEGACY_POL - N3_PHY_CONST_BASE, *schedule)
    struct.pack_into("<256I", blob, N3_PHY_CRC_TABLE - N3_PHY_CONST_BASE, *_crc_table())
    desc_table = []
    for initial in range(128):
        mask, state = _feedback(initial, 16)
        desc_table.append(state | (mask << 16))
    struct.pack_into(
        "<128I",
        blob,
        N3_PHY_DESC_TABLE - N3_PHY_CONST_BASE,
        *desc_table,
    )
    # The upper endpoint keeps both Q15 components in signed range.
    # A normalized maximum component of 512..1024 gives indices 64..512.
    for index in range(64, 513):
        gain = math.isqrt((32767 * 256) ** 2 // ((index + 1) << 12))
        struct.pack_into("<I", blob, N3_PHY_INV_MAG - N3_PHY_CONST_BASE + 4 * index, gain)
    return bytes(blob)


def emit_fft64_direct(
    asm: ca.CevaAsm,
    input_acc: int,
    output_addr: int,
) -> None:
    """Use the resident four-vector kernel or the full profile's FFT tables."""
    fft64.emit_call(asm, input_acc, output_addr)
    return


def emit_store_result_const(asm: ca.CevaAsm, offset: int, value: int) -> None:
    asm.mov32_d(value, 0)
    asm.mov32_r(N3_PHY_RESULT_DMEM + offset, 2)
    asm.nop(5)
    asm.stw(0, 2, post_inc=False)
    asm.nop(2)


def emit_load_state(asm: ca.CevaAsm, offset: int, dst: int) -> None:
    asm.mov32_r(N3_PHY_STATE_DMEM + offset, 2)
    asm.nop(3)
    asm.ldw(2, dst, post_inc=False)
    asm.nop(5)


def emit_store_state(asm: ca.CevaAsm, offset: int, src: int) -> None:
    asm.mov32_r(N3_PHY_STATE_DMEM + offset, 2)
    asm.nop(3)
    asm.stw(src, 2, post_inc=False)
    asm.nop(2)


def load_word(asm: ca.CevaAsm, address: int, reg: int) -> None:
    asm.mov32_r(address, "r2")
    asm.nop(3)
    asm.ldw(2, reg, post_inc=False)
    asm.nop(5)


# OP31 has finished reading these raw DDMA lanes before OP33 is called.
# Keep the header FFT, rotation and scores out of the suspended OP34 state.
HEADER_IQ = 0x00020000
HEADER_STATE = 0x00021000
HEADER_NCO = 0x00021100
HEADER_RETRY = HEADER_STATE + ST_BYTES
HEADER_RETRY_MAX_BACKLOG = 4
HEADER_SHED_BACKLOG = 9
assert HEADER_RETRY_MAX_BACKLOG < HEADER_SHED_BACKLOG < 11
assert HEADER_RETRY + 4 <= HEADER_NCO
assert HEADER_NCO + 128 <= 0x21180  # OP31 cold-start comparison word
assert N3_PHY_NCO_DMEM + 128 <= N3_PHY_PILOT_EXPECT_DMEM
HEADER_FFT = 0x00021200
HEADER_SUM = 0x00021600
HEADER_SIGNS = 0x00021700
assert HEADER_IQ + 4 * HEADER_SAMPLES <= HEADER_STATE
assert HEADER_SIGNS + 16 <= soft.PRODUCTS


def emit_result_from_state(asm: ca.CevaAsm, field: int, offset: int) -> None:
    emit_load_state(asm, offset, 4)
    asm.mov32_r(N3_PHY_RESULT_DMEM + field, "r2")
    asm.nop(3)
    asm.stw(4, 2, post_inc=False)
