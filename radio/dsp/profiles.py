# SPDX-License-Identifier: GPL-3.0-or-later
"""Bounded HT20, MCS1, STBC1, LDPC 1/2 profiles in the resident receiver."""

from __future__ import annotations

import struct
from dataclasses import dataclass


@dataclass(frozen=True)
class Profile:
    length: int
    symbols: int
    codewords: int
    z: int

    @property
    def samples(self) -> int:
        return 800 + 80 * self.symbols

    def layout(self) -> list[tuple[int, int, int]]:
        """Received systematic, parity and repeated bits in each codeword."""
        payload = 16 + 8 * self.length
        capacity = self.symbols * 104
        k = 12 * self.z
        shortened = self.codewords * k - payload
        punctured = max(0, payload + self.codewords * k - capacity)
        repeated = max(0, capacity - payload - self.codewords * k)

        def distribute(total: int, index: int) -> int:
            whole, extra = divmod(total, self.codewords)
            return whole + (index < extra)

        words = [
            (k - distribute(shortened, i), k - distribute(punctured, i), distribute(repeated, i))
            for i in range(self.codewords)
        ]
        assert all(0 <= rep <= info <= k and 0 < parity <= k for info, parity, rep in words)
        assert sum(info for info, _, _ in words) == payload
        assert sum(map(sum, words)) == capacity
        return words


# 24-byte MAC, WFB data header, AEAD tag, packet header and FCS.
# The upper limit is the largest frame that fits the resident Q3 window.
MIN_LENGTH = 56
MAX_LENGTH = 1271


def profile_for(length: int) -> Profile:
    """Specialize n3_ht_ldpc_params_r12 to this bounded HT20/STBC1 link."""
    if not MIN_LENGTH <= length <= MAX_LENGTH:
        raise ValueError("length outside the resident WFB profile")
    payload = 16 + 8 * length
    symbols = 2 * ((payload + 103) // 104)
    capacity = symbols * 104
    if capacity <= 1296:
        z, words = 54, 1
    elif capacity <= 1944:
        z, words = 81, 1
    elif capacity <= 2592:
        z, words = 54, 2
    else:
        z, words = 81, (payload + 971) // 972
    parity = words * 12 * z
    shortened = parity - payload
    punctured = max(0, payload + parity - capacity)
    if (10 * punctured > parity and 5 * shortened < 6 * punctured) or 10 * punctured > 3 * parity:
        symbols += 2
    return Profile(length, symbols, words, z)


PROFILES = tuple(profile_for(length) for length in range(MIN_LENGTH, MAX_LENGTH + 1))
BY_LENGTH = {p.length: p for p in PROFILES}
LONG = BY_LENGTH[MAX_LENGTH]
assert LONG == Profile(1271, 196, 11, 81)
assert len(PROFILES) % 16 == 0
assert all(p.samples <= LONG.samples and p.codewords <= LONG.codewords for p in PROFILES)


# The two variants differ only in HT-SIG bit 25 ("not sounding").
# Compare all coded data tones, excluding pilots, DC and guard tones.
HEADER_VARIANTS = (1, 0)
HEADER_MAX_ERRORS = 7
HEADER_SAMPLES = 560
HEADER_TABLE = 0x00017400
HEADER_MASKS = HEADER_TABLE + 16 * len(PROFILES)
HEADER_VECTORS = HEADER_MASKS + 128 * 4
HEADER_FIRST_LENGTHS = HEADER_VECTORS + 6 * 64
HEADER_LAST_LENGTHS = HEADER_FIRST_LENGTHS + 64
PROFILE_TABLE = 0x0001D400

LEGACY_LTF = (
    0,
    0,
    0,
    0,
    0,
    0,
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
    0,
    0,
    0,
    0,
    0,
)
LEGACY_DATA = tuple(k for k in range(6, 59) if k not in (11, 25, 32, 39, 53))


def header_codeword(profile: Profile, not_sounding: int, *, wide: bool = False) -> list[int]:
    """Convolutionally encode one admissible HT-SIG, including CRC and tail."""
    flags = (not_sounding << 25) | (1 << 26) | (1 << 28) | (1 << 30)
    value = 1 | (int(wide) << 7) | (profile.length << 8) | flags
    bits = [(value >> i) & 1 for i in range(34)]
    crc = 0xFF
    for bit in bits:
        feedback = bit ^ (crc >> 7)
        crc = ((crc << 1) & 0xFF) ^ (7 if feedback else 0)
    bits.extend(((~crc) >> i) & 1 for i in reversed(range(8)))
    bits.extend([0] * 6)
    state = 0
    out = [0] * 96
    for i, bit in enumerate(bits):
        reg = (bit << 6) | state
        for j, polynomial in enumerate((0o133, 0o171)):
            symbol, k = divmod(2 * i + j, 48)
            out[48 * symbol + 3 * (k % 16) + k // 16] = (reg & polynomial).bit_count() & 1
        state = reg >> 1
    return out


def _header_signs(length: int, flag: int) -> tuple[int, ...]:
    """Signs of Im(HT-SIG * conj(L-LTF)), in natural FFT bin order."""
    coded = header_codeword(Profile(length, 0, 0, 0), flag)
    words = [0] * 4
    for i, bit in enumerate(coded):
        k = LEGACY_DATA[i % 48]
        fft_bin = (i // 48) * 64 + (k + 32) % 64
        negative = (bit == 0) ^ (LEGACY_LTF[k] < 0)
        words[fft_bin // 32] |= int(negative) << (fft_bin % 32)
    return tuple(words)


def header_delta() -> tuple[int, ...]:
    return tuple(a ^ b for a, b in zip(_header_signs(0, 1), _header_signs(0, 0)))


def build_header_table(*, full_size_first: bool = False) -> bytes:
    """Transpose groups of 16 candidates for CEVA's native vector loads."""
    # The CRC plus convolutional encoder is affine in the eleven length
    # bits and the flag. Test every possible XOR difference at build time.
    base = _header_signs(0, 1)
    delta = header_delta()
    assert sum(word.bit_count() for word in delta) > 2 * HEADER_MAX_ERRORS
    blob = bytearray()
    rows = []
    for length in range(1 << 11):
        signs = _header_signs(length, 1)
        alternate = tuple(a ^ b for a, b in zip(signs, delta))
        assert alternate == _header_signs(length, 0)
        if length:
            for candidate in (signs, alternate):
                distance = sum((a ^ b).bit_count() for a, b in zip(base, candidate))
                assert distance > 2 * HEADER_MAX_ERRORS
        if MIN_LENGTH <= length <= MAX_LENGTH:
            rows.append(signs)
            if len(rows) == 16:
                for vector in zip(*rows):
                    blob.extend(struct.pack("<16I", *vector))
                rows.clear()
    assert not rows and HEADER_TABLE + len(blob) == HEADER_MASKS
    for i in range(128):
        data = (i + 32) % 64 in LEGACY_DATA
        blob.extend(struct.pack("<I", (1 << (i % 32)) if data else 0))
    assert HEADER_TABLE + len(blob) == HEADER_VECTORS
    for value in (0x55555555, 0x33333333, 0x0F0F0F0F, 0xFF, HEADER_MAX_ERRORS + 1, 16):
        blob.extend(struct.pack("<I", value) * 16)
    assert HEADER_TABLE + len(blob) == HEADER_FIRST_LENGTHS
    blob.extend(struct.pack("<16I", *range(MIN_LENGTH, MIN_LENGTH + 16)))
    if full_size_first:
        assert HEADER_TABLE + len(blob) == HEADER_LAST_LENGTHS
        blob.extend(struct.pack("<16I", *range(MAX_LENGTH - 15, MAX_LENGTH + 1)))
    return bytes(blob)


def build_profile_table() -> bytes:
    """Two words per length used by both OP33 and OP34.

    The first holds frame samples, Alamouti pairs, word count and Z.
    The second holds the unadjusted information count and total number
    of following LLRs (parity plus any repeated bits). Each remainder
    affects only the first few words, as in the portable receiver.
    """
    blob = bytearray()
    for p in PROFILES:
        payload = 16 + 8 * p.length
        k = 12 * p.z
        shr, shr_extra = divmod(p.codewords * k - payload, p.codewords)
        diff = p.symbols * 104 - payload - p.codewords * k
        adjust, extra = divmod(abs(diff), p.codewords)
        repeated = diff > 0
        info = k - shr
        following = k + (adjust if repeated else -adjust)
        assert 0 < info < 1024 and 0 < following < 2048
        assert p.symbols // 2 < 128 and p.codewords < 16
        assert shr_extra < 16 and extra < 16
        for i, (n, parity, rep) in enumerate(p.layout()):
            assert n == info - (i < shr_extra)
            assert parity + rep == following + (1 if repeated else -1) * (i < extra)
            assert rep <= n
        shape = p.samples | ((p.symbols // 2) << 16) | (p.codewords << 24) | ((p.z == 54) << 28)
        split = info | (following << 10) | (shr_extra << 21) | (extra << 25) | (repeated << 29)
        blob.extend(struct.pack("<II", shape, split))
    return bytes(blob)
