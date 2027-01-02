# SPDX-License-Identifier: MIT
"""Assemble the resident HT20 and HT40 images for the N3 receiver."""

from __future__ import annotations

import struct
from pathlib import Path

import ceva_asm
import ceva_sim
import dsp_container
import dsp_kernels as kern

from . import (
    cursor,
    direct,
    diversity,
    exact,
    fft,
    handoff,
    header,
    ht40,
    ingest,
    layout,
    ldpc,
    ldpc_fast,
    phy,
    quad,
    rate,
    resident,
    scan,
    selftest,
    window,
)
from .dma import emit_sub_ddma
from .profiles import (
    HEADER_TABLE,
    PROFILE_TABLE,
    build_header_table,
    build_profile_table,
)

LDPC_SOURCE = Path(__file__).resolve().parents[1] / "phy/n3_phy_ldpc.c"
DEFAULT_BOOT_ADDR = 0x73340000
DEFAULT_STAGE_ADDR = 0x73350000
N3_CONST_DMEM = 0x00014000

RPC_MBOX_DMEM = 0x00000100
RPC_MBOX_MAGIC_ADDR = RPC_MBOX_DMEM + 0x00  # DSP writes 0x53325250 ("S2RP") when ready
RPC_MBOX_CMD_ADDR = RPC_MBOX_DMEM + 0x04  # ARM writes non-zero op; DSP clears to 0 on done
RPC_MBOX_A4_ADDR = RPC_MBOX_DMEM + 0x18  # arg4 (scalar return value)
RPC_MBOX_STAT_ADDR = RPC_MBOX_DMEM + 0x1C  # DSP writes 0x53324f4b ("S2OK") on completion
RPC_BATCH_REM_ADDR = 0x00000164
RPC_MAGIC_READY = 0x53325250  # "S2RP"
RPC_STATUS_OK = 0x53324F4B  # "S2OK"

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


def build_n3_const_blob() -> bytes:
    """DMEM constants shared by N3 HT20 CEVA tasks."""
    blob = bytearray(0x1300)
    # 64 complex-lane XOR masks: 0xffffffff for a negative HT-LTF sign.
    masks = [0xFFFFFFFF if sign < 0 else 0 for sign in HT_LTF_64]
    struct.pack_into("<64I", blob, 0x000, *masks)
    # One in both packed int16 lanes.
    struct.pack_into("<16I", blob, 0x100, *([0x00010001] * 16))
    matrix = ldpc.load_base_matrix_1944(LDPC_SOURCE)
    base = [value for row in matrix for value in row]
    struct.pack_into("<288i", blob, 0x200, *base)
    vectors = (
        (0x800, 127),
        (0x840, -127),
        (0x880, 31),
        (0x8C0, -31),
        (0x900, 13),
        (0x940, 8),
        (0x980, 0),
        (0x9C0, -1),
    )
    offset = ldpc_fast.PACKED_INFINITY_ADDR - N3_CONST_DMEM
    assert 0xA00 <= offset <= 0xC00 - 64
    struct.pack_into("<32h", blob, offset, *([ldpc_fast.PACKED_INFINITY] * 32))
    for offset, value in vectors:
        struct.pack_into("<32h", blob, offset, *([value] * 32))
    for col in range(24):
        struct.pack_into("<32h", blob, 0xC00 + col * 64, *([col] * 32))
    assert layout.N3_PHY_CONST_BASE == N3_CONST_DMEM + len(blob)
    blob.extend(layout.build_phy_const_blob())
    for bins, address in {0: scan.N3_Q3_SCAN_LTS_DMEM, **scan.N3_Q3_SHIFTED_LTS}.items():
        offset = address - N3_CONST_DMEM
        if bins:
            assert offset >= len(blob)
            blob.extend(bytes(offset + 256 - len(blob)))
        for k, (re, im) in enumerate(scan.lts_template(bins)):
            struct.pack_into("<hh", blob, offset + k * 4, re, im)
    for bins, address in scan.N3_Q3_MIRROR_LTS.items():
        assert N3_CONST_DMEM + len(blob) == address
        for re, im in scan.lts_template(-bins):
            blob.extend(struct.pack("<hh", re, -im))
    assert len(blob) % 32 == 0 and N3_CONST_DMEM + len(blob) <= kern.CLEAN_DMEM_TBL_BASE
    return bytes(blob)


def assemble(*, wide: bool) -> tuple[bytes, bytes]:
    """Build a streaming, two-projection image and validate its boot sequence."""
    boot_bytes, boot_words = kern.build_clean_bootstrap(
        boot_addr=DEFAULT_BOOT_ADDR,
        stage_addr=DEFAULT_STAGE_ADDR,
        entry_pmem=0x000002D0,
    )
    fft_table = fft.build_table()
    n3_ldpc_matrix = ldpc.load_base_matrix_1944(LDPC_SOURCE)
    asm = ceva_asm.CevaAsm(0x000002C0)
    asm.q3_wide = wide
    asm.pad_to(0x000002D0)
    asm.sp_init_dmem()
    asm.vec_init(enable_stride=True, include_modg=True)
    asm.vlbf(1, "vps0")
    asm.vlbf(3, "vmsn0")
    asm.nop(3)

    asm.mov32_r(RPC_MBOX_CMD_ADDR, 0)
    asm.mov32_r(RPC_MBOX_STAT_ADDR, 1)
    asm.mov32_r(RPC_BATCH_REM_ADDR, 2)
    asm.mov32_d(0, 0)
    asm.nop(3)
    asm.stw(0, 0, post_inc=False)
    asm.stw(0, 1, post_inc=False)
    asm.stw(0, 2, post_inc=False)
    selftest.emit(asm)
    asm.vec_init(enable_stride=True, include_modg=True)
    asm.vlbf(1, "vps0")
    asm.vlbf(3, "vmsn0")
    asm.nop(3)
    asm.mov32_r(RPC_MBOX_MAGIC_ADDR, 0)
    asm.mov32_r(0x733F0000, 1)
    asm.mov32_d(RPC_MAGIC_READY, 0)
    asm.nop(3)
    asm.stw(0, 0, post_inc=False)
    asm.stw(0, 1, post_inc=False)
    asm.nop(2)

    asm.label("poll_loop")
    asm.mov32_r(RPC_MBOX_CMD_ADDR, 4)
    asm.nop(2)
    asm.ldw(4, 1, post_inc=False)
    asm.nop(4)
    asm.cmp_eq_zero(1, pr=0)
    asm.nop(2)
    asm.br("poll_loop", cc="pr0")
    asm.nop(2)

    asm.label("dispatch_op")
    resident.emit(asm)
    ingest.emit_q3_ingest_handler(asm, dma_timeout="rx_no_dma", diversity=True)
    scan.emit_q3_scan_handler(asm, prefer_train=True, selector=resident.KERNEL, native_input=True)
    window.emit_q3_window_handler(asm, adaptive=True, retry_current=True)
    header.emit_header_classifier(asm, backlog_addr=resident.BACKLOG, full_size_first=True)
    phy.emit_q3_phy_handler(
        asm,
        None,
        n3_ldpc_matrix,
        short_matrix=ldpc.load_base_matrix(LDPC_SOURCE, 1296),
        resident=True,
        packed_flag=resident.PACKED,
    )

    asm.label("cmd_done")
    asm.mov32_r(RPC_MBOX_A4_ADDR, 1)
    asm.nop(2)
    asm.stw(0, 1, post_inc=False)
    asm.vec_init(enable_stride=True, include_modg=True)
    asm.vlbf(1, "vps0")
    asm.vlbf(3, "vmsn0")
    asm.nop(2)
    resident.emit_return(asm)
    asm.mov32_r(RPC_MBOX_STAT_ADDR, 0)
    asm.mov32_r(RPC_MBOX_CMD_ADDR, 1)
    asm.mov32_d(RPC_STATUS_OK, 0)
    asm.mov32_d(0, 1)
    asm.nop(3)
    asm.stw(0, 0, post_inc=False)
    asm.nop(2)
    asm.stw(1, 1, post_inc=False)
    asm.nop(2)
    asm.br("poll_loop")
    asm.nop(4)

    emit_sub_ddma(asm, is_out=False, label="sub_ddma_in", max_polls=resident.MAX_DMA_POLLS, split=True)
    if wide:
        emit_sub_ddma(asm, is_out=True, label="usb_stage", max_polls=resident.MAX_DMA_POLLS)
    ldpc.emit_ldpc_subroutines(asm)
    ldpc_fast.emit_fast_ldpc_subroutines(asm, parallel_scan=True)
    fft.emit(asm)

    sec0_pmem, words = asm.finalize(align_bytes=32)
    verify_ack(words, asm.labels)
    if not wide:
        quad.verify(words, asm.labels)
        handoff.verify(words, asm.labels)
    n3_const_blob = build_n3_const_blob()
    headers = build_header_table(full_size_first=True)
    layouts = build_profile_table()
    if wide:
        layouts = ht40.tables(layouts)
    assert fft.TABLE + len(fft_table) <= HEADER_TABLE
    assert HEADER_TABLE + len(headers) <= kern.CLEAN_FFT_SCRATCH_A
    assert kern.CLEAN_FFT_SCRATCH_B + 0x400 <= PROFILE_TABLE
    assert PROFILE_TABLE + len(layouts) <= ingest.N3_Q3_RAW_DMEM
    test_input = selftest.build_input()
    assert ingest.N3_Q3_RAW_DMEM + len(test_input) <= exact.TAPS
    assert exact.TAPS + 64 * 64 <= rate.FIXTURE

    sec_list = [
        (1, 0x000002C0, sec0_pmem),
        (2, fft.TABLE, fft_table),
        (2, N3_CONST_DMEM, n3_const_blob),
        (2, layout.N3_PHY_CRC_SLICES, layout.build_word_tables()),
        (2, HEADER_TABLE, headers),
        (2, PROFILE_TABLE, layouts),
        (2, ingest.N3_Q3_RAW_DMEM, test_input),
        (2, rate.FIXTURE, rate.build_fixture(wide=wide) + rate.build_table()),
        (2, window.DIAG_DMEM, bytes(0x70000 - window.DIAG_DMEM)),
    ]
    # The boot test reuses the join scratch before streaming starts.
    assert selftest.CODES + 4 * selftest.SAMPLES <= window.JOIN_DMEM + 0x1000
    sec_list.extend(
        [
            (2, window.JOIN_DMEM + 0x1000, rate.difference_fixture(wide=wide)),
            (2, resident.BASE, bytes(resident.SIZE)),
            (2, cursor.BASE, (diversity if wide else quad).initial_state()),
        ]
    )
    for _, address, payload in sec_list:
        assert address % 32 == len(payload) % 32 == 0
    container = dsp_container.pack_container(sec_list)
    if len(container) > direct.HISTORY_OFFSET - 0x100:
        raise ValueError("Receiver overlaps the soft-decision slots")
    container = container.ljust(direct.HISTORY_OFFSET + direct.HISTORY_BYTES, b"\0")
    parsed, _ = dsp_container.parse_container(container)
    assert len(parsed) == len(sec_list)
    verify_bootstrap(boot_words, container)
    return boot_bytes, container


def verify_ack(words: list[int], labels: dict[str, int]) -> None:
    """Run the actual acknowledgement branches, including a wrapped M7 clock."""
    r = resident
    sim = ceva_sim.CevaSim(words, base_addr=0x2C0, strict_timing=True)
    sim.modg = 0x1B
    read, write = sim.read_u32, sim.write_u32

    def run(start: str, stop: str) -> None:
        sim.run(labels[start], stop_at={labels[stop]}, max_packets=sim.pkt + 1500)
        assert not sim.hazards

    write(r.STATE, r.RUNNING)
    write(r.DONE, 10)
    write(r.ACK, 9)
    write(r.PENDING, 11)
    write(r.TX_READY, 1)
    write(r.PULSE, 0xFFFFFF00)
    run("rx_publish", "rx_idle")
    assert read(r.ACK_SINCE) == 0xFFFFFF00 and read(r.ACK_WAIT) == 1
    write(r.ACK_WAIT, r.MAX_IDLE - 1)
    write(r.PULSE, 0x300)
    write(r.BACKLOG, 1)
    run("rx_publish", "rx_no_held")
    assert read(r.ACK_LONG) == 1 and read(r.ACK_PEAK) == 1024
    write(r.HELD, 12)
    run("rx_publish", "rx_save_0")
    write(r.SLOTS[0], 12)
    write(r.HELD, 13)
    run("rx_publish", "rx_save_1")
    write(r.SLOTS[1], 13)
    write(r.HELD, 14)
    run("rx_publish", "rx_idle")
    assert read(r.DROPS) == 0 and read(r.HELD) == 14
    write(r.PULSE, r.ACK_TIMEOUT_TICKS - 0x101)
    run("rx_publish", "rx_idle")
    assert read(r.ACK_LONG) == 1 and read(r.ACK_PEAK) == r.ACK_TIMEOUT_TICKS - 1
    run("rx_dma_begin", "rx_dma_poll")
    run("rx_background", "rx_idle")
    assert not read(r.RESUME_DMA) and read(r.TX_READY) == 1
    assert read(r.DONE) == 10 and read(r.PENDING) == 11
    write(r.ACK, 10)
    run("rx_publish", "rx_commit")
    write(r.ACK, 9)
    write(r.PULSE, r.ACK_TIMEOUT_TICKS - 0x100)
    run("rx_publish", "rx_exit")
    assert read(r.STATE) == r.NO_ACK
    write(r.ACK, 11)
    run("rx_publish", "rx_exit")
    assert read(r.STATE) == r.BAD_ACK and read(r.DONE) == 10


def verify_bootstrap(boot_words: list[int], container: bytes, stage_addr: int = DEFAULT_STAGE_ADDR) -> None:
    """
    Timing-check and functionally verify the clean-room `0x73340000` bootstrap loader
    in `CevaSim(strict_timing=True)` against the real packed container at `stage_addr`.
    """
    sim = ceva_sim.CevaSim(
        boot_words,
        base_addr=0x73340000,
        strict_timing=True,
        cpm_regs={0x10: 0, 0x24: 0},  # busy bit 29 = 0
    )
    sim.load_bytes(stage_addr, container)
    # Run until the final `SQ.br{t} 0x000002d0` (outside 0x73340000 code range!)
    try:
        sim.run(start_addr=0x73340000, max_packets=5000)
        raise AssertionError("Bootstrap did not jump to PMEM 0x000002d0!")
    except ceva_sim.SimError as e:
        assert "0x000002d0" in str(e), f"Unexpected bootstrap exit: {e}"
    # Verify final CPM registers matched the 2 sections in `container`!
    secs, _ = dsp_container.parse_container(container)
    pmem_secs = [s for s in secs if s.sec_type == 1]
    dmem_secs = [s for s in secs if s.sec_type == 2]
    assert sim.modg == 0x001B
    assert sim.sc[31] == 0x0007EFFC  # SP in local DMEM
    assert sim.vux == 1 and sim.stride0 == 0x0C and sim.stride1 == 0
    if pmem_secs:
        p0 = pmem_secs[-1]
        assert sim.cpm.get(0x08) == stage_addr + p0.offset + 32
        assert sim.cpm.get(0x0C) == p0.dst_addr
        assert sim.cpm.get(0x10) == p0.size
    if dmem_secs:
        d0 = dmem_secs[-1]
        assert sim.cpm.get(0x1C) == stage_addr + d0.offset + 32
        assert sim.cpm.get(0x20) == d0.dst_addr
        assert sim.cpm.get(0x24) == (0x1C000000 | d0.size)
