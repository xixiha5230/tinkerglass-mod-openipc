# SPDX-License-Identifier: GPL-3.0-or-later
"""Two synchronized 20 MS/s slices of one HT40 transmission.

RXDFE translates the two halves separately. The legacy preamble and
HT-SIG are duplicated on the halves, so OP31..33 can acquire on the sum.
Payload carriers are distinct. Preserve both Q4 projections atomically
for the joint 108-tone STBC decoder, never apply the HT20 payload MRC.
"""

from __future__ import annotations

import struct

import ceva_asm as ca

from . import ingest, layout, profiles, scan
from . import resident as rx
from . import window as win

MASK = profiles.PROFILE_TABLE + len(profiles.PROFILES) * 8
PRIVATE = 0x48000
LAST_HEADERS = rx.ACTIVE_TARGET + 4
assert LAST_HEADERS + 4 <= rx.OUTBOX
# The USB header is owned by the AP. Only its fixed, non-overlapping
# payload window is addressable by this receiver. See ap_rx.h.
OUTBOX = 0x7330B040
FORMAT = 5
COLD = 92  # private OP34 HT20 power-on LDPC self-test


def symbols(length: int) -> int:
    """802.11n MCS1, STBC1, long GI, R=1/2. Count on either 20 MS/s branch."""
    if not profiles.MIN_LENGTH <= length <= profiles.MAX_LENGTH:
        raise ValueError("length outside WFB profile")
    pl = 16 + 8 * length
    n = 2 * ((pl + 215) // 216)
    av = n * 216
    if av <= 1296:
        k = 972 if av - pl >= 732 else 648
    elif av <= 1944:
        k = 972
    elif av <= 2592:
        k = 1944 if av - pl >= 1458 else 1296
    else:
        k = 972 * ((pl + 971) // 972)
    puncture = max(0, pl + k - av)
    if (10 * puncture > k and 5 * (k - pl) < 6 * puncture) or 10 * puncture > 3 * k:
        n += 2
    return n


def samples(length: int) -> int:
    return 800 + 80 * symbols(length)


MAX_SAMPLES = max(samples(p.length) for p in profiles.PROFILES)
STORAGE = 2 * ((MAX_SAMPLES + 63) & ~63)
assert MAX_SAMPLES == 8480 and STORAGE == 17024
assert rx.LOW + 2 * rx.BANK <= PRIVATE and PRIVATE + STORAGE <= 0x60000
assert OUTBOX == ingest.N3_Q3_RING_BASE + 0x8B000 + 64
assert OUTBOX - 64 >= ingest.N3_Q3_RING_BASE + ingest.N3_Q3_RING_BYTES + 4096
assert OUTBOX + MAX_SAMPLES * 2 <= 0x73310000 and OUTBOX % 64 == 0
assert MASK + 512 <= ingest.N3_Q3_RAW_DMEM


def tables(ht20: bytes) -> bytes:
    """Keep OP34's cold test intact. Real OP33 uses only the low 16 bits."""
    out = bytearray(ht20)
    for p in profiles.PROFILES:
        if p.length != COLD:
            struct.pack_into("<I", out, 8 * (p.length - profiles.MIN_LENGTH), samples(p.length))
    assert profiles.PROFILE_TABLE + len(out) == MASK

    # The CRC and convolutional encoder are affine. Toggling CBW is the
    # same 96-bit sign change at every length, before *both* matchers.
    def delta(p):
        return [
            a ^ b
            for a, b in zip(
                profiles.header_codeword(p, 1), profiles.header_codeword(p, 1, wide=True), strict=True
            )
        ]

    diff = delta(profiles.LONG)
    assert diff == delta(profiles.PROFILES[0]) and any(diff)
    masks = [0] * 128
    for i, value in enumerate(diff):
        bin_ = (profiles.LEGACY_DATA[i % 48] + 32) % 64
        masks[64 * (i // 48) + bin_] = -value
    return bytes(out) + struct.pack("<128i", *masks)


def start(a: ca.CevaAsm) -> None:
    # OP35 is single-shot, after the cold test and before the first tile.
    a.label("wide_start")
    rx._set(a, profiles.PROFILE_TABLE + 8 * (COLD - profiles.MIN_LENGTH), samples(COLD))
    rx._set(a, LAST_HEADERS, 0)
    a.label("wide_started")


def hold_projection(a: ca.CevaAsm) -> None:
    """Keep the HT40 mixing phase stable across DMA tile boundaries.

    Before OP33 has locked, an LTF and part of its payload can already be
    in the previous tile. Unlike an HT20 diversity pair the two sub-bands
    carry unrelated data. Re-estimation on those samples rotates only the
    upper half. Allow a new phase at acquisition and on 6.4 ms boundaries
    without a completed header, retaining the normal active-window guard.
    """
    rx._load(a, rx.BLOCKS, 4)
    a.mov32_d(63, 5)
    a.nop(5)
    a.band(4, 5)
    a.nop(5)
    rx._require_zero(a, 5, "div_end")
    rx._load(a, rx.READY_COUNT, 4)
    rx._load(a, LAST_HEADERS, 5)
    rx._store(a, LAST_HEADERS, 4)
    a.sub(4, 5, 5)
    a.nop(5)
    rx._require_zero(a, 5, "div_end")


def header(a: ca.CevaAsm) -> None:
    """Convert just the CBW bit contribution to the 20 MHz matcher domain."""
    rx._load(a, scan.RPC_MBOX_CMD_ADDR, 4)
    rx._zero(a, 4, "wide_boot_header")
    a.mov32_r(layout.HEADER_FFT + 512, 0)
    a.mov32_r(MASK, 1)
    a.mov32_r(layout.HEADER_FFT + 512, 2)
    a.mov32_r(64, "s0")
    a.nop(4)
    for i in range(8):
        a.vlddw(0, i, mode="s0")
        a.vlddw(1, i + 8, mode="s0")
    for i in range(8):
        a.vxor(i, i + 8, i)
    for i in range(8):
        a.vsub16(i, i + 8, i)
    for i in range(8):
        a.vstdw(i, 2, mode="s0")
    a.nop(3)
    a.label("wide_boot_header")


def _copy(a: ca.CevaAsm, name: str, dest: int) -> None:
    a.mov32_r(dest, 1)
    a.mov32_d(STORAGE // 4, 2)
    a.nop(5)
    win._emit_copy_vectors(a, name, 2, spaced=False)


def snapshot(a: ca.CevaAsm) -> None:
    """Both new and cached jobs publish the same compact, private layout."""
    from . import mrc

    rx._load(a, rx.CACHED, 4)
    rx._zero(a, 4, "wide_direct")
    rx._load(a, rx.SLOT_ADDR, 10)
    a.mov_d_to_r(0, 10)
    _copy(a, "wide_cached", PRIVATE)
    rx._go(a, "wide_result")
    a.label("wide_direct")
    rx._set(a, rx.SLOT_ADDR, PRIVATE)
    mrc.cache(a, pack=True, label="wide_pack_end", samples=STORAGE // 2)
    a.label("wide_result")
    rx._set(a, rx.P, layout.N3_PHY_RESULT_MAGIC)
    rx._set(a, rx.P + layout.RS_STATUS, FORMAT)
    rx._copy(a, rx.PENDING, rx.P + layout.RS_FLAGS)
    rx._copy(a, rx.WIN_STATE + win.ST_MIRROR, rx.P + layout.RS_CFO_Q29)
    rx._copy(a, rx.ACTIVE_LENGTH, rx.P + layout.RS_LENGTH)
    rx._copy(a, rx.ACTIVE_TARGET, rx.P + layout.RS_SYMBOLS)
    rx._set(a, rx.P + layout.RS_PHASE, 0)
    rx._set(a, rx.TX_READY, 1)
    # The normal rearm path restores the parked younger frame, if any.
    rx._go(a, "wide_release")


def commit(a: ca.CevaAsm) -> None:
    """Run only after the AP releases the preceding USB transfer.

    The receive DDMA has already completed at rx_schedule. Issue exactly
    one bounded outbound transfer. Refuse a malformed count before the
    hardware sees it. A timeout stops OP35 without publishing DONE.
    """
    rx._load(a, rx.ACTIVE_TARGET, 4)
    a.mov32_d(MAX_SAMPLES, 5)
    a.mov32_d(31, 6)
    a.nop(5)
    rx._negative(a, 4, "rx_bad_slice")
    rx._zero(a, 4, "rx_bad_slice")
    a.sub(5, 4, 5)
    a.band(4, 6)
    a.nop(5)
    rx._negative(a, 5, "rx_bad_slice")
    rx._require_zero(a, 6, "rx_bad_slice")
    a.mov32_d(PRIVATE, 0)
    a.mov32_d(OUTBOX, 1)
    a.add(4, 4, 2)
    a.nop(5)
    a.call_label("wide_stage")
    a.nop(2)
    rx._zero(a, 3, "rx_no_dma")
