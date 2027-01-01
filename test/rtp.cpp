// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the actual FFmpeg SDP demuxer entirely in memory.
#include "wfb/ffmpeg_rtp.h"
#include "gray_frame.h"
#include <cassert>

int main()
{
    av_log_set_level(AV_LOG_QUIET);
    const auto gop = n3test::main_gop();
    using Bytes = std::vector<uint8_t>;
    uint16_t sequence = 65534;
    uint32_t timestamp = UINT32_MAX - 1501, source = 1;
    unsigned pictures = 0;
    Bytes last;
    n3wf::FFmpegVideo video([&](const uint8_t *data, size_t length, uint32_t pts) {
        int key;
        assert(pts == timestamp && nir_live_hevc(data, length, &key));
        last.assign(data, data + length);
        ++pictures;
    });
#if OPENIPC_DEBUG
    timing_histogram assembly{};
    video.measure_assembly(assembly);
#endif
    assert(video.open());
    auto send = [&](const Bytes &nal, bool marker) {
        auto packet = n3test::make_rtp(sequence++, timestamp, marker, nal);
        AV_WB32(packet.data() + 8, source);
        video.feed(packet.data(), packet.size());
        if (marker) timestamp += 1500;
    };
    auto keyframe = [&]() {
        for (unsigned i = 0; i < 4; ++i) send(gop[i], i == 3);
    };

    send(gop[4], true);
    assert(pictures == 0);
    keyframe(); // sequence and timestamp wrap
    send(gop[4], true);
    assert(pictures == 2);
#if OPENIPC_DEBUG
    assert(!video.stats().gaps);
#endif

    // The sender sometimes wraps an unfragmented slice as a complete FU.
    // Require byte-for-byte equality with the usual single-NAL form.
    for (size_t size = 1213; size <= 1215; ++size) {
        auto slice = gop[4];
        slice.resize(size - 13, 0x53);
        send(slice, true);
        const auto expected = last;
        slice[0] = 98;
        slice.insert(slice.begin() + 2, 0xc1);
        send(slice, true);
        assert(last == expected);
    }
    assert(pictures == 8);

    // A missing SPS damages its whole picture and invalidates the prior
    // configuration. Only the next complete keyframe can restore delivery.
    send(gop[0], false);
    ++sequence;
    send(gop[2], false);
    send(gop[3], true);
    send(gop[4], true);
    assert(pictures == 8);
#if OPENIPC_DEBUG
    assert(video.stats().lost_packets == 1);
#endif
    keyframe();
    assert(pictures == 9);
    ++source;
    sequence = 40000;
    send(gop[5], true);
    assert(pictures == 9);
    keyframe();
    assert(pictures == 10);

    // Emulate a powered-off camera returning mid-GOP. Discard the
    // unfinished picture even if the sender reuses its previous SSRC.
    const auto complete = last;
    for (unsigned i = 0; i < 100; ++i) {
        const unsigned before = pictures;
        send(gop[0], false);
        send(gop[1], false);
        if (i % 4 >= 2) ++source;
        sequence = i % 2 ? 40000 : 0;
        timestamp = 0;
        send(gop[4], true);
        assert(pictures == before);
        keyframe();
        assert(pictures == before + 1 && last == complete);
        send(gop[5], true);
        assert(pictures == before + 2);
    }
    assert(video.stats().access_units == pictures);
#if OPENIPC_DEBUG
    assert(assembly.count == pictures);
#endif
}
