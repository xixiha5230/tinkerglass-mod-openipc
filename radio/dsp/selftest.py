# SPDX-License-Identifier: GPL-3.0-or-later
"""Receive-only power-on check, run before the Q3 mailbox becomes ready.

Two payload-free HT20 preambles exercise the actual quantizer, scan,
IQ unpack, window append and header classifier. A separate 92-byte
synthetic plain frame tests OP34, LDPC-1944 and FCS. No DMA, public
slot or sequence is involved. Clear the test frame and PHY state
before reporting readiness.
"""

from __future__ import annotations

import struct

import ceva_asm as ca

from . import header, ingest, layout, rate, scan, soft, window
from .profiles import BY_LENGTH, HEADER_SAMPLES, LEGACY_DATA, _header_signs

LENGTH = 1271
SAMPLES = HEADER_SAMPLES
RESULT = window.DIAG_DMEM
MAGIC = 0x54513253  # S2QT
CODES = window.JOIN_DMEM
EXPECTED = ingest.N3_Q3_RAW_DMEM + 8 * SAMPLES
SPLIT_LENGTH = 116
SPLIT_CFO = -559_000
PREFIX, FIRST = 5, 267
SPLIT_CODES = EXPECTED + 8 * SAMPLES + 4 * PREFIX
SPLIT = (window.SPLIT_TEST - RESULT) // 4
SCAN = scan.N3_Q3_SCAN_RESULT_DMEM
TEST_PROFILE = BY_LENGTH[92]
PHY_DATA = EXPECTED + 8 * SAMPLES + 4 * (SAMPLES + 16)
PHY_EXPECTED = PHY_DATA + 4 * TEST_PROFILE.samples
PHY_WORD = (window.PHY_TEST - RESULT) // 4
assert TEST_PROFILE.z == 81 and TEST_PROFILE.codewords == 1
assert PHY_EXPECTED + 96 <= ingest.N3_Q3_COMPACT_DMEM
assert SAMPLES == 560 and SPLIT_CODES + 4 * (SAMPLES + 16 - PREFIX) <= ingest.N3_Q3_COMPACT_DMEM
assert (PREFIX + FIRST) % 16 == 0 and 0 < FIRST < SAMPLES
assert RESULT + 64 <= window.TRACE


def build_input() -> bytes:
    """Same 8-byte lane stride as DDMA. The inactive word has unrelated data."""
    import numpy as np

    from .signals import _preamble_before_ht_stf

    symbols = (BY_LENGTH[LENGTH].samples - 800) // 80
    x = _preamble_before_ht_stf(LENGTH, symbols)[:SAMPLES]
    iq = np.rint(np.column_stack((x.real, x.imag)) * (1600 / abs(x).max())).astype("<i2")
    raw = bytearray()
    expected = bytearray()
    for n, (i, q) in enumerate(iq.tolist()):
        raw.extend(struct.pack("<hhI", i, q, 0x55AA0000 + n))
        a, b = (min(3, max(-4, (v + 128) // 256)) for v in (i, q))
        # The public code is the low six bits of the independent detail
        # reference. Keep all three comparisons with one 8-byte record.
        expected.extend(
            struct.pack("<HHhh", (i & 0xFFC0) | (a & 7) | ((b & 7) << 3), (q & 0xFFC0) | 8, a * 4, b * 4)
        )
    assert len(raw) == len(expected) == 8 * SAMPLES
    # A second, pre-quantized short header uses the other HT-SIG variant.
    # Its first segment has an unaligned source and the second segment an
    # unaligned destination. Both have a scalar tail.
    symbols = (BY_LENGTH[SPLIT_LENGTH].samples - 800) // 80
    y = _preamble_before_ht_stf(SPLIT_LENGTH, symbols, not_sounding=True)[:SAMPLES]
    y *= np.exp(2j * np.pi * SPLIT_CFO * np.arange(SAMPLES) / 20_000_000)
    y = np.rint(np.column_stack((y.real, y.imag)) * (1600 / abs(y).max())).astype(np.int32)
    a, b = np.clip((y + 128) // 256, -4, 3).T
    split = np.full(SAMPLES + 16, 0xFFFFFFFF, dtype="<u4")
    split[PREFIX : PREFIX + SAMPLES] = (a & 7) | ((b & 7) << 3)
    # The deterministic 92-byte plain PSDU exercises a complete LDPC-1944
    # codeword. It cannot be accepted as a WFB frame.
    from .signals import _make_psdu, generate

    psdu = _make_psdu(TEST_PROFILE.length)
    full = generate(len(psdu), psdu=psdu, cfo_hz=-35_000)
    assert len(full) == TEST_PROFILE.samples
    v = np.rint(np.column_stack((full.real, full.imag)) * (2048 / abs(full).max())).astype(np.int32)
    a, b = np.clip((v + 128) // 256, -4, 3).T
    # The rich path sees exactly the original signed IQ after rounding.
    # Set the low Q3 field to zero so a fallback cannot pass this test.
    codes = (((a * 512) & 65535) | (b * 512 << 16) | (1 << 19)).astype("<u4")

    # Keep the original carrier test exact on U and supply a distinct
    # attenuated, opposite phase copy for the second matched filter.
    def pair(x):
        return ((x * 4 & 31) << 11) | ((-x * 2 & 31) << 6)

    codes = (pair(a) | (pair(b) << 16) | (1 << 19)).astype("<u4")
    return bytes(raw + expected) + split.tobytes() + codes.tobytes() + psdu.ljust(96, b"\0")


def _save(asm: ca.CevaAsm, word: int, reg: int) -> None:
    asm.mov32_r(RESULT + 4 * word, "r7")
    asm.nop(3)
    asm.stw(reg, 7)


def emit(asm: ca.CevaAsm) -> None:
    # The cleared command is zero only before RPC readiness. Reuse the
    # existing kernels without adding a host-callable opcode or DMA source.
    asm.mov32_d(CODES, 10)
    asm.mov32_d(SAMPLES, 2)
    asm.nop(5)
    asm.call_label("sub_n3_q3_fused")
    asm.nop(2)
    asm.mov32_r(RESULT + 4, "r7")
    asm.nop(3)
    asm.stw_r(6, 7)
    for reg, value in enumerate((CODES, scan.N3_Q3_SCAN_DECODED_DMEM, SAMPLES, SCAN)):
        asm.mov32_d(value, reg)
    asm.nop(5)
    asm.br("n3_q3_scan_from_args")
    asm.nop(2)

    asm.label("n3_q3_test_after_scan")
    # OR all per-lane differences. Any wrong code or unpacked IQ word must
    # fail even when the final HT-SIG would tolerate those particular errors.
    asm.mov32_r(CODES, "r0")
    asm.mov32_r(scan.N3_Q3_SCAN_DECODED_DMEM, "r1")
    asm.mov32_r(EXPECTED, "r2")
    asm.mov32_r(ingest.N3_Q3_COMPACT_DMEM, "r3")
    asm.mov32_d(63, 6)
    asm.mov32_r(-SAMPLES, "g6")
    asm.mov32_d(0, 8)
    asm.mov32_d(0, 9)
    asm.nop(5)
    asm.label("n3_q3_test_compare")
    asm.ldw(0, 0, post_inc=True)
    asm.ldw(1, 1, post_inc=True)
    asm.ldw(2, 2, post_inc=True)
    asm.ldw(2, 3, post_inc=True)
    asm.ldw(3, 4, post_inc=True)
    asm.adds_r(14, 1, 14)
    asm.nop(4)
    asm.sub(4, 2, 4)
    asm.band(6, 2)
    asm.sub(1, 3, 1)
    asm.nop(4)
    asm.sub(0, 2, 0)
    asm.nop(5)
    asm.bor(4, 0)
    asm.tsts_bit(6, 31)
    asm.nop(4)
    asm.bor(0, 8)
    asm.bor(1, 9)
    asm.br("n3_q3_test_compare", cc="prs0")
    asm.nop(4)
    _save(asm, 2, 8)
    _save(asm, 3, 9)
    for dest, word in enumerate((11, 3, 4, 12, 13), 4):
        layout.load_word(asm, SCAN + 4 * word, 0)
        _save(asm, dest, 0)
    asm.mov32_r(CODES, "r0")
    asm.nop(3)
    asm.br("n3_q3_header_from_r0")
    asm.nop(2)

    asm.label("n3_q3_test_after_header")
    layout.load_word(asm, RESULT, 4)
    window._branch_zero(asm, 4, "n3_q3_test_first_header")
    asm.br("n3_q3_test_split_header")
    asm.nop(2)
    asm.label("n3_q3_test_first_header")
    _save(asm, 9, 6)
    for i in range(4):
        layout.load_word(asm, layout.HEADER_SIGNS + 4 * i, 0)
        _save(asm, 10 + i, 0)
    layout.load_word(asm, layout.HEADER_STATE + layout.ST_CFO_Q29, 0)
    _save(asm, 14, 0)
    layout.load_word(asm, SCAN + 56, 0)
    _save(asm, 15, 0)
    window._emit_store_const(asm, RESULT, 1)
    for offset, count in ((0, FIRST), (FIRST, SAMPLES - FIRST)):
        asm.mov32_d(SPLIT_CODES + 4 * offset, 0)
        asm.mov32_d(count, 1)
        asm.nop(5)
        asm.call_label("sub_n3_q3_window_append")
        asm.nop(2)
    window._emit_load_state(asm, window.ST_FILLED, 0)
    _save(asm, SPLIT, 0)
    window._emit_store_const(asm, window.N3_Q3_WINDOW_STATE_DMEM + window.ST_FILLED, 0)
    asm.br("n3_q3_classify_header")
    asm.nop(2)

    asm.label("n3_q3_test_split_header")
    _save(asm, SPLIT + 2, 6)
    layout.load_word(asm, layout.HEADER_STATE + layout.ST_CFO_Q29, 0)
    _save(asm, SPLIT + 3, 0)
    for i in range(4):
        layout.load_word(asm, layout.HEADER_SIGNS + 4 * i, 0)
        _save(asm, SPLIT + 4 + i, 0)
    asm.mov32_r(window.N3_Q3_WINDOW_DMEM, "r0")
    asm.mov32_r(SPLIT_CODES, "r1")
    asm.mov32_r(window.N3_Q3_WINDOW_DMEM, "r2")
    asm.mov32_r(-SAMPLES, "g6")
    asm.mov32_d(0, 8)
    asm.mov32_d(0, 9)
    asm.nop(5)
    asm.label("n3_q3_test_split_compare")
    asm.ldw(0, 0, post_inc=True)
    asm.ldw(1, 1, post_inc=True)
    asm.adds_r(14, 1, 14)
    asm.nop(4)
    asm.sub(0, 1, 0)
    asm.stw(9, 2, post_inc=True)
    asm.tsts_bit(6, 31)
    asm.nop(3)
    asm.bor(0, 8)
    asm.br("n3_q3_test_split_compare", cc="prs0")
    asm.nop(4)
    _save(asm, SPLIT + 1, 8)
    _emit_phy_test(asm)
    _emit_soft_test(asm)
    rate.emit_selftest(asm, window.SPLIT_TEST + 4)
    window._emit_store_const(asm, RESULT, MAGIC)


def _emit_phy_test(asm: ca.CevaAsm) -> None:
    """Run OP34 once before readiness, without a public slot or sequence."""
    n = TEST_PROFILE.samples
    for offset in (0, n // 2):
        asm.mov32_d(PHY_DATA + 4 * offset, 0)
        asm.mov32_d(n // 2, 1)
        asm.nop(5)
        asm.call_label("sub_n3_q3_window_append")
        asm.nop(2)
    window._emit_load_state(asm, window.ST_FILLED, 8)
    window._emit_store_const(asm, window.N3_Q3_WINDOW_STATE_DMEM + window.ST_FILLED, 0)
    power = window.N3_Q3_WINDOW_STATE_DMEM + window.ST_LAST_EXACT_SCORE
    window._emit_store_const(asm, power, layout.DETAIL_MIN_SCORE)
    asm.mov32_d(0, 7)
    asm.mov32_d(TEST_PROFILE.length, 9)
    asm.nop(5)
    asm.br("n3phy_init")
    asm.nop(2)

    asm.label("n3_q3_test_after_phy")
    window._emit_store_const(asm, power, 0)
    out = layout.N3_PHY_RESULT_DMEM
    for i in range(15):
        layout.load_word(asm, out + 4 * i, 0)
        _save(asm, PHY_WORD + i, 0)
    asm.mov32_r(out + layout.N3_PHY_RESULT_MPDU_OFS, "r0")
    asm.mov32_r(PHY_EXPECTED, "r1")
    asm.mov32_r(-(TEST_PROFILE.length // 4), "g6")
    asm.mov32_d(0, 8)
    asm.nop(5)
    asm.label("n3_q3_test_psdu")
    asm.ldw(0, 0, post_inc=True)
    asm.ldw(1, 1, post_inc=True)
    asm.adds_r(14, 1, 14)
    asm.nop(4)
    asm.sub(0, 1, 0)
    asm.tsts_bit(6, 31)
    asm.nop(4)
    asm.bor(0, 8)
    asm.br("n3_q3_test_psdu", cc="prs0")
    asm.nop(4)
    _save(asm, PHY_WORD + 15, 8)
    asm.mov32_r(64, "s0")
    asm.vxor(0, 0, 0)
    asm.nop(5)
    for addr, size in ((out, layout.N3_PHY_RESULT_BYTES), (window.N3_Q3_WINDOW_DMEM, n * 4)):
        assert size % 64 == 0
        asm.mov32_r(addr, "r0")
        asm.mov32_r(-(size // 64), "g6")
        asm.nop(5)
        label = f"n3_q3_test_clear_{addr}"
        asm.label(label)
        asm.adds_r(14, 1, 14)
        asm.vstdw(0, 0, mode="s0")
        asm.nop(3)
        asm.tsts_bit(6, 31)
        asm.nop(2)
        asm.br(label, cc="prs0")
        asm.nop(2)
    asm.mov32_r(layout.N3_PHY_STATE_DMEM, "r2")
    asm.mov32_d(0, 0)
    asm.nop(5)
    for _ in range(layout.ST_BYTES // 4):
        asm.stw(0, 2, post_inc=True)
    asm.nop(3)


def _emit_soft_test(asm: ca.CevaAsm) -> None:
    """Exercise the live soft matcher after its DMA scratch can be reused.

    OP34 leaves the split header FFT intact. Replace 18 data tones with
    deliberately wrong, low-confidence signs. Store the recovered length
    alongside the sample count, without touching live header counters.
    """
    header.emit_products(asm, soft.PRODUCTS)
    signs = _header_signs(SPLIT_LENGTH, 1)
    for sym in range(2):
        for k in LEGACY_DATA[::5][:9]:
            j = 64 * sym + (k + 32) % 64
            negative = (signs[j // 32] >> (j % 32)) & 1
            value = 0x00010000 if negative else 0xFFFF0000
            window._emit_store_const(asm, soft.PRODUCTS + 4 * j, value)
    asm.call_label("sub_n3sig_soft_match")
    asm.nop(2)
    asm.shift(6, 16, 5, logical=True)
    layout.load_word(asm, window.SPLIT_TEST, 4)
    asm.bor(5, 4)
    asm.nop(5)
    _save(asm, SPLIT, 4)
