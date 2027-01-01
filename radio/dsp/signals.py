# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic OFDM preambles and payloads for the receiver's boot self-test."""

from __future__ import annotations

import struct
import zlib

import numpy as np

SAMPLE_RATE = 20_000_000.0
HT_LENGTH_DEFAULT = 1271
HT_LENGTHS = range(56, HT_LENGTH_DEFAULT + 1)
H0_DEFAULT = 0.9 + 0.2j
H1_DEFAULT = 0.4 - 0.6j
CSD_SAMPLES_DEFAULT = 8

_LONG_SHIFTED = np.array(
    [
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
    ],
    dtype=np.complex128,
)
_HT_LTF_SHIFTED = _LONG_SHIFTED.copy()
_HT_LTF_SHIFTED[4] = 1
_HT_LTF_SHIFTED[5] = 1
_HT_LTF_SHIFTED[59] = -1
_HT_LTF_SHIFTED[60] = -1

_LEGACY_POLARITY = np.array(
    [
        1,
        1,
        1,
        1,
        -1,
        -1,
        -1,
        1,
        -1,
        -1,
        -1,
        -1,
        1,
        1,
        -1,
        1,
        -1,
        -1,
        1,
        1,
        -1,
        1,
        1,
        -1,
        1,
        1,
        1,
        1,
        1,
        1,
        -1,
        1,
        1,
        1,
        -1,
        1,
        1,
        -1,
        -1,
        1,
        1,
        1,
        -1,
        1,
        -1,
        -1,
        -1,
        1,
        -1,
        1,
        -1,
        -1,
        1,
        -1,
        -1,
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
        -1,
        1,
        -1,
        1,
        -1,
        1,
        1,
        -1,
        -1,
        -1,
        1,
        1,
        -1,
        -1,
        -1,
        -1,
        1,
        -1,
        -1,
        1,
        -1,
        1,
        1,
        1,
        1,
        -1,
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
        -1,
        1,
        1,
        -1,
        1,
        -1,
        1,
        1,
        1,
        -1,
        -1,
        1,
        -1,
        -1,
        -1,
        1,
        1,
        1,
        -1,
        -1,
        -1,
        -1,
        -1,
        -1,
        -1,
    ],
    dtype=np.int8,
)

_DATA_SC_HT = [i for i in range(4, 61) if i not in (11, 25, 32, 39, 53)]
_DATA_SC_LEGACY = [i for i in range(6, 59) if i not in (11, 25, 32, 39, 53)]
_PILOT_SC = (11, 25, 39, 53)
_PILOT_VAL = (1, 1, 1, -1)
_PILOT_STS2_0 = (1, 1, -1, -1)
_PILOT_STS2_1 = (1, -1, -1, 1)

# The 1296-bit rate-1/2 code has the same parity recursion. Only
# the twelve systematic columns are needed by the transmitter.
_BASE_1296_R12 = np.array(
    [
        [40, -1, -1, -1, 22, -1, 49, 23, 43, -1, -1, -1],
        [50, 1, -1, -1, 48, 35, -1, -1, 13, -1, 30, -1],
        [39, 50, -1, -1, 4, -1, 2, -1, -1, -1, -1, 49],
        [33, -1, -1, 38, 37, -1, -1, 4, 1, -1, -1, -1],
        [45, -1, -1, -1, 0, 22, -1, -1, 20, 42, -1, -1],
        [51, -1, -1, 48, 35, -1, -1, -1, 44, -1, 18, -1],
        [47, 11, -1, -1, -1, 17, -1, -1, 51, -1, -1, -1],
        [5, -1, 25, -1, 6, -1, 45, -1, 13, 40, -1, -1],
        [33, -1, -1, 34, 24, -1, -1, -1, 23, -1, -1, 46],
        [1, -1, 27, -1, 1, -1, -1, -1, 38, -1, 44, -1],
        [-1, 18, -1, -1, 23, -1, -1, 8, 0, 35, -1, -1],
        [49, -1, 17, -1, 30, -1, -1, -1, 34, -1, -1, 19],
    ],
    dtype=np.int16,
)

_BASE_1944_R12 = np.array(
    [
        [57, -1, -1, -1, 50, -1, 11, -1, 50, -1, 79, -1, 1, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1],
        [3, -1, 28, -1, 0, -1, -1, -1, 55, 7, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1],
        [30, -1, -1, -1, 24, 37, -1, -1, 56, 14, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1],
        [62, 53, -1, -1, 53, -1, -1, 3, 35, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1],
        [40, -1, -1, 20, 66, -1, -1, 22, 28, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1],
        [0, -1, -1, -1, 8, -1, 42, -1, 50, -1, -1, 8, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1],
        [69, 79, 79, -1, -1, -1, 56, -1, 52, -1, -1, -1, 0, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1],
        [65, -1, -1, -1, 38, 57, -1, -1, 72, -1, 27, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1],
        [64, -1, -1, -1, 14, 52, -1, -1, 30, -1, -1, 32, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1],
        [-1, 45, -1, 70, 0, -1, -1, -1, 77, 9, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1],
        [2, 56, -1, 57, 35, -1, -1, -1, -1, -1, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0],
        [24, -1, 61, -1, 60, -1, -1, 27, 51, -1, -1, 16, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0],
    ],
    dtype=np.int16,
)


def _ifft_shifted(freq: np.ndarray) -> np.ndarray:
    return np.fft.ifft(np.fft.ifftshift(freq))


def _ofdm_symbol(freq_shifted: np.ndarray, cp: int = 16) -> np.ndarray:
    time = _ifft_shifted(freq_shifted)
    return np.concatenate([time[-cp:], time])


def _apply_csd(freq: np.ndarray, count: int) -> np.ndarray:
    if not count:
        return freq
    subcarrier = np.arange(64, dtype=np.float64) - 32.0
    return freq * np.exp(-1j * 2.0 * np.pi * subcarrier * count / 64.0)


def _bytes_to_bits(data: bytes) -> np.ndarray:
    return np.unpackbits(np.frombuffer(data, dtype=np.uint8), bitorder="little").astype(np.uint8)


def _scramble(bits: np.ndarray, seed: int = 0x5D) -> np.ndarray:
    state = seed & 0x7F
    out = np.empty_like(bits)
    for i, bit in enumerate(bits):
        feedback = ((state >> 6) ^ (state >> 3)) & 1
        out[i] = int(bit) ^ feedback
        state = ((state << 1) | feedback) & 0x7F
    return out


def _parity(value: int) -> int:
    return value.bit_count() & 1


def _conv_encode(bits: np.ndarray) -> np.ndarray:
    out = np.empty(len(bits) * 2, dtype=np.uint8)
    state = 0
    for i, bit in enumerate(bits):
        reg = (int(bit) << 6) | state
        out[2 * i] = _parity(reg & 0o133)
        out[2 * i + 1] = _parity(reg & 0o171)
        state = (reg >> 1) & 0x3F
    return out


def _interleave_legacy(bits: np.ndarray, n_cbps: int, n_bpsc: int) -> np.ndarray:
    stride = max(n_bpsc // 2, 1)
    out = np.empty_like(bits)
    for base in range(0, len(bits), n_cbps):
        for k in range(n_cbps):
            first = (n_cbps // 16) * (k % 16) + (k // 16)
            second = stride * (first // stride) + (first + n_cbps - (16 * first) // n_cbps) % stride
            out[base + second] = bits[base + k]
    return out


def _map_bpsk(bits: np.ndarray) -> np.ndarray:
    return (2.0 * bits.astype(np.float64) - 1.0).astype(np.complex128)


def _map_qpsk(bits: np.ndarray) -> np.ndarray:
    pairs = bits.reshape(-1, 2)
    real = 2.0 * pairs[:, 0] - 1.0
    imag = 2.0 * pairs[:, 1] - 1.0
    return (real + 1j * imag) / np.sqrt(2.0)


def _lsig_bits(length: int) -> np.ndarray:
    bits = np.zeros(24, dtype=np.uint8)
    rate_code = 0b1011  # 6 Mbps
    for i in range(4):
        bits[i] = (rate_code >> i) & 1
    for i in range(12):
        bits[5 + i] = (length >> i) & 1
    bits[17] = int(np.bitwise_xor.reduce(bits[:17]))
    return bits


def _ht_sig_crc(bits: np.ndarray) -> int:
    c = 0xFF
    for bit in bits[:34]:
        feedback = int(bit) ^ ((c >> 7) & 1)
        c = (c << 1) & 0xFF
        if feedback:
            c ^= 0x07
    return (~c) & 0xFF


def _ht_sig_bits(length: int, *, not_sounding: bool = False, wide: bool = False) -> np.ndarray:
    bits = np.zeros(48, dtype=np.uint8)
    mcs = 1
    for i in range(7):
        bits[i] = (mcs >> i) & 1
    bits[7] = int(wide)
    for i in range(16):
        bits[8 + i] = (length >> i) & 1
    bits[25] = int(not_sounding)
    bits[26] = 1
    bits[28] = 1  # STBC1
    bits[30] = 1  # LDPC
    crc = _ht_sig_crc(bits)
    for i in range(8):
        bits[34 + i] = (crc >> (7 - i)) & 1
    return bits


def _control_symbol(
    bits48: np.ndarray,
    *,
    rotate: bool,
    legacy_polarity: int,
) -> np.ndarray:
    freq = np.zeros(64, dtype=np.complex128)
    points = _map_bpsk(bits48)
    if rotate:
        points *= 1j
    for index, subcarrier in enumerate(_DATA_SC_LEGACY):
        freq[subcarrier] = points[index]
    for pilot, subcarrier in zip(_PILOT_VAL, _PILOT_SC):
        freq[subcarrier] = pilot * legacy_polarity
    return _ofdm_symbol(freq)


def _ldpc_encode_r12(info_bits: np.ndarray) -> np.ndarray:
    assert len(info_bits) in (648, 972)
    z = len(info_bits) // 12
    matrix = _BASE_1296_R12 if z == 54 else _BASE_1944_R12
    x = np.zeros((12, z), dtype=np.uint8)
    for row in range(12):
        for col in range(12):
            shift = int(matrix[row, col])
            if shift < 0:
                continue
            x[row] ^= np.roll(info_bits[col * z : (col + 1) * z], -shift)
    parity = np.zeros((12, z), dtype=np.uint8)
    parity[0] = np.bitwise_xor.reduce(x, axis=0)
    for row in range(1, 12):
        if row == 1:
            parity[row] = x[0] ^ np.roll(parity[0], -1)
        elif row == 7:
            parity[row] = x[row - 1] ^ parity[0] ^ parity[row - 1]
        else:
            parity[row] = x[row - 1] ^ parity[row - 1]
    return np.concatenate([info_bits, parity.ravel()])


def _ldpc_coded_bits(psdu: bytes, seed: int = 0x5D, *, wide: bool = False) -> np.ndarray:
    length = len(psdu)
    if length not in HT_LENGTHS:
        raise ValueError(f"expected a tested rate-1/2 LDPC profile in {HT_LENGTHS}")
    payload = np.zeros(16 + 8 * length, dtype=np.uint8)
    payload[16:] = _bytes_to_bits(psdu)
    scrambled = _scramble(payload, seed)

    n_pld = len(scrambled)
    n_cbps = 216 if wide else 104
    n_sym = 2 * ((n_pld + n_cbps - 1) // n_cbps)
    n_avbits = n_sym * n_cbps
    # The shortest WFB frame has more than 648 coded bits. For this
    # range only the 1296- and 1944-bit rate-1/2 codes are needed.
    k = 972
    if n_avbits <= 1296 and n_avbits - n_pld < 732:
        k = 648
    elif 1944 < n_avbits <= 2592 and n_avbits - n_pld < 1458:
        k = 648
    n_cw = (n_pld + k - 1) // k
    n_shrt = max(0, n_cw * k - n_pld)
    n_punc = max(0, n_cw * 2 * k - n_avbits - n_shrt)
    parity_total = n_cw * k
    if (10 * n_punc > parity_total and 5 * n_shrt < 6 * n_punc) or 10 * n_punc > 3 * parity_total:
        n_sym += 2
        n_avbits += 2 * n_cbps
        n_punc = max(0, n_cw * 2 * k - n_avbits - n_shrt)
    n_rep = max(0, n_avbits - n_cw * 2 * k + n_shrt)
    fixtures = {
        110: (0, 76, 4, 18),
        116: (160, 352, 0, 20),
        1210: (0, 24, 136, 188),
        1271: (492, 508, 0, 196),
    }
    if not wide and length in fixtures:
        assert (n_punc, n_shrt, n_rep, n_sym) == fixtures[length]

    shrt_base, shrt_extra = divmod(n_shrt, n_cw)
    punc_base, punc_extra = divmod(n_punc, n_cw)
    rep_base, rep_extra = divmod(n_rep, n_cw)
    out: list[int] = []
    at = 0
    for cw in range(n_cw):
        shrt = shrt_base + (1 if cw < shrt_extra else 0)
        punc = punc_base + (1 if cw < punc_extra else 0)
        info_len = k - shrt
        parity_len = k - punc
        info = np.zeros(k, dtype=np.uint8)
        info[:info_len] = scrambled[at : at + info_len]
        at += info_len
        codeword = _ldpc_encode_r12(info)
        out.extend(codeword[:info_len].tolist())
        out.extend(codeword[k : k + parity_len].tolist())
        rep = rep_base + (cw < rep_extra)
        assert rep <= info_len
        out.extend(codeword[:rep].tolist())
    assert at == n_pld
    coded = np.asarray(out, dtype=np.uint8)
    assert len(coded) == n_avbits
    return coded


def _make_psdu(length: int) -> bytes:
    if length < 5:
        raise ValueError("frame length must be at least 5 bytes")
    body = bytes(((37 * i + 11) & 0xFF) for i in range(length - 4))
    fcs = zlib.crc32(body) & 0xFFFFFFFF
    return body + struct.pack("<I", fcs)


def _data_symbol_freq(
    data_points: np.ndarray,
    symbol_index: int,
    *,
    pilots: bool,
) -> np.ndarray:
    freq = np.zeros(64, dtype=np.complex128)
    for index, subcarrier in enumerate(_DATA_SC_HT):
        freq[subcarrier] = data_points[index]
    if pilots:
        polarity = _LEGACY_POLARITY[(symbol_index + 3) % 127]
        for k, subcarrier in enumerate(_PILOT_SC):
            freq[subcarrier] = _PILOT_VAL[(k + symbol_index) % 4] * polarity
    return freq


def _insert_ht_pilots(
    freq: np.ndarray,
    symbol_index: int,
    values: tuple[int, ...],
) -> None:
    polarity = _LEGACY_POLARITY[(symbol_index + 3) % 127]
    for k, subcarrier in enumerate(_PILOT_SC):
        freq[subcarrier] = values[(k + symbol_index) % 4] * polarity


def generate(
    length: int = HT_LENGTH_DEFAULT,
    *,
    psdu: bytes | None = None,
    h0: complex = H0_DEFAULT,
    h1: complex = H1_DEFAULT,
    cfo_hz: float = 0.0,
    prefix_zeros: int = 0,
    suffix_zeros: int = 0,
    ht_gain: float = 1.0,
    csd_samples: int = CSD_SAMPLES_DEFAULT,
) -> np.ndarray:
    if not np.isfinite(ht_gain) or ht_gain <= 0.0:
        raise ValueError("ht_gain must be a positive finite value")
    if not 0 <= csd_samples < 64:
        raise ValueError("csd_samples must be in 0..63")
    psdu = _make_psdu(length) if psdu is None else psdu
    if len(psdu) != length:
        raise ValueError("psdu length does not match HT length")
    coded = _ldpc_coded_bits(psdu)
    points = _map_qpsk(coded)
    n_sym = len(points) // 52

    preamble = _preamble_before_ht_stf(length, n_sym)
    ltf_time = _ofdm_symbol(_HT_LTF_SHIFTED)
    ltf_sts1 = _ofdm_symbol(_apply_csd(_HT_LTF_SHIFTED, csd_samples))
    ltf_symbols = np.concatenate(
        [
            h0 * ltf_time + h1 * ltf_sts1,
            -h0 * ltf_time + h1 * ltf_sts1,
        ]
    )

    data: list[np.ndarray] = []
    for symbol_pair in range(0, n_sym, 2):
        s0 = points[symbol_pair * 52 : (symbol_pair + 1) * 52]
        s1 = points[(symbol_pair + 1) * 52 : (symbol_pair + 2) * 52]
        even_sts0_data = _data_symbol_freq(s0, symbol_pair, pilots=False)
        odd_sts0_data = _data_symbol_freq(s1, symbol_pair + 1, pilots=False)
        # HT20 with N_STS=2 uses independent cyclic pilot sequences on the two
        # space-time streams.  Only the data tones participate in Alamouti.
        even_sts1_data = -np.conj(odd_sts0_data)
        odd_sts1_data = np.conj(even_sts0_data)
        even_sts0 = even_sts0_data.copy()
        odd_sts0 = odd_sts0_data.copy()
        _insert_ht_pilots(even_sts0, symbol_pair, _PILOT_STS2_0)
        _insert_ht_pilots(odd_sts0, symbol_pair + 1, _PILOT_STS2_0)
        even_sts1_freq = even_sts1_data.copy()
        odd_sts1_freq = odd_sts1_data.copy()
        _insert_ht_pilots(even_sts1_freq, symbol_pair, _PILOT_STS2_1)
        _insert_ht_pilots(odd_sts1_freq, symbol_pair + 1, _PILOT_STS2_1)
        even = h0 * _ofdm_symbol(even_sts0) + h1 * _ofdm_symbol(_apply_csd(even_sts1_freq, csd_samples))
        odd = h0 * _ofdm_symbol(odd_sts0) + h1 * _ofdm_symbol(_apply_csd(odd_sts1_freq, csd_samples))
        data.extend([even, odd])
    ht_samples = np.concatenate([ltf_symbols, *data]) * ht_gain
    samples = np.concatenate([h0 * preamble, ht_samples]).astype(np.complex128)

    if cfo_hz:
        n = np.arange(len(samples))
        samples *= np.exp(1j * 2.0 * np.pi * cfo_hz * n / SAMPLE_RATE)
    if prefix_zeros:
        samples = np.concatenate(
            [
                np.zeros(prefix_zeros, dtype=np.complex128),
                samples,
            ]
        )
    if suffix_zeros:
        samples = np.concatenate(
            [
                samples,
                np.zeros(suffix_zeros, dtype=np.complex128),
            ]
        )
    return samples


def _preamble_before_ht_stf(
    length: int,
    n_sym: int,
    *,
    not_sounding: bool = False,
    wide: bool = False,
) -> np.ndarray:
    stf_freq = np.zeros(64, dtype=np.complex128)
    values = {
        -24: 1 + 1j,
        -20: -1 - 1j,
        -16: 1 + 1j,
        -12: -1 - 1j,
        -8: -1 - 1j,
        -4: 1 + 1j,
        4: -1 - 1j,
        8: -1 - 1j,
        12: 1 + 1j,
        16: 1 + 1j,
        20: 1 + 1j,
        24: 1 + 1j,
    }
    for subcarrier, value in values.items():
        stf_freq[32 + subcarrier] = value * np.sqrt(13.0 / 6.0)
    stf_time = _ifft_shifted(stf_freq)
    lstf = np.tile(stf_time[:16], 10)

    ltf_time = _ifft_shifted(_LONG_SHIFTED)
    lltf = np.concatenate([ltf_time[32:], ltf_time, ltf_time])

    lsig = _control_symbol(
        _interleave_legacy(_conv_encode(_lsig_bits(3 * (n_sym + 5) - 3)), 48, 1),
        rotate=False,
        legacy_polarity=int(_LEGACY_POLARITY[0]),
    )
    htsig_bits = _ht_sig_bits(length, not_sounding=not_sounding, wide=wide)
    htsig_coded = _conv_encode(htsig_bits)
    htsig1 = _control_symbol(
        _interleave_legacy(htsig_coded[:48], 48, 1),
        rotate=True,
        legacy_polarity=int(_LEGACY_POLARITY[1]),
    )
    htsig2 = _control_symbol(
        _interleave_legacy(htsig_coded[48:], 48, 1),
        rotate=True,
        legacy_polarity=int(_LEGACY_POLARITY[2]),
    )
    htstf_gap = np.zeros(80, dtype=np.complex128)
    return np.concatenate([lstf, lltf, lsig, htsig1, htsig2, htstf_gap])
