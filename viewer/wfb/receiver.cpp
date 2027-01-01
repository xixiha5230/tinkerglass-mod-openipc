// SPDX-License-Identifier: GPL-3.0-or-later
// One WFB receiver per selection. Both pipes use a little-endian 32-bit
// byte length. Input includes the 802.11 FCS, output is one Annex B AU.
#include "ffmpeg_rtp.h"
#include "session_buffer.h"
#include "rx.hpp"
#include "wifibroadcast.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <sodium.h>
#include "wfb_meter.h"

namespace {

using n3wf::FFmpegVideo;

constexpr uint32_t kDefaultLinkId = 7669206u;
constexpr uint32_t kDefaultRadioPort = 0u;
constexpr size_t kWfbHeaderBytes = 24u;
constexpr size_t kWfbFcsBytes = 4u;
constexpr size_t kMaxRecordBytes = 1271u;

struct WfbPayload {
    const uint8_t *data = nullptr;
    size_t length = 0;
    uint8_t packet_type = 0;
};

enum WfbExtractStatus {
    WFB_EXTRACT_OK = 0,
    WFB_EXTRACT_INVALID = -1,
    WFB_EXTRACT_WRONG_CHANNEL = -2,
};

// Only the viewer reads stdout. Diagnostics must never enter this pipe.
bool write_access_unit(const uint8_t *annexb, size_t length)
{
    if (!annexb || !length || length > UINT32_MAX) return false;
    const uint32_t bytes = static_cast<uint32_t>(length);
    return std::fwrite(&bytes, sizeof(bytes), 1, stdout) == 1 &&
           std::fwrite(annexb, 1, length, stdout) == length &&
           std::fflush(stdout) == 0;
}

class BridgeAggregator final : public Aggregator {
public:
    BridgeAggregator(
        const std::string &key_path,
        uint32_t channel_id,
        FFmpegVideo &depacketizer)
        : Aggregator(key_path, 0, channel_id), depacketizer_(depacketizer)
    {
    }

    void submit(const WfbPayload &payload)
    {
        // The internal modem has no radiotap metadata. WFB-ng stops
        // reading signal fields at the first unused antenna ID (0xff).
        // The OSD uses fragment counters, independent of these fields.
        constexpr uint8_t unused[RX_ANT_MAX] = {0xff};
        constexpr int8_t unknown[RX_ANT_MAX] = {};
        process_packet(payload.data, payload.length, 0, unused, unknown,
                       unknown, 0, 0, 0, nullptr);
        // Upstream normally discards these hashes at dump_stats(). This
        // receiver never consumes the unique count. Leave FEC, authentication
        // and the session counters untouched.
        if (count_p_uniq.size() >= 512) count_p_uniq.clear();
    }

protected:
    void send_to_socket(const uint8_t *payload, uint16_t packet_size) override
    {
        depacketizer_.feed(payload, packet_size);
    }

private:
    FFmpegVideo &depacketizer_;
};

enum class ReadResult { Record, End, Error };

ReadResult read_record(
    FILE *input, uint64_t ordinal, std::vector<uint8_t> &frame)
{
    uint8_t bytes[4];
    const size_t count = std::fread(bytes, 1, sizeof(bytes), input);
    if (count != sizeof(bytes)) {
        if (std::ferror(input)) {
            std::fprintf(stderr, "WFB_BRIDGE: MPDU input read failed: %s\n",
                         std::strerror(errno));
        } else if (count == 0) {
            return ReadResult::End;
        } else {
            std::fprintf(stderr, "WFB_BRIDGE: truncated MPDU length\n");
        }
        return ReadResult::Error;
    }
    const uint32_t length = static_cast<uint32_t>(bytes[0]) |
                            (static_cast<uint32_t>(bytes[1]) << 8) |
                            (static_cast<uint32_t>(bytes[2]) << 16) |
                            (static_cast<uint32_t>(bytes[3]) << 24);
    if (length == 0 || length > kMaxRecordBytes) {
        std::fprintf(stderr, "WFB_BRIDGE: invalid MPDU record %llu length=%u\n",
                     static_cast<unsigned long long>(ordinal), length);
        return ReadResult::Error;
    }
    frame.resize(length);
    if (std::fread(frame.data(), 1, length, input) != length) {
        std::fprintf(stderr, "WFB_BRIDGE: truncated MPDU record\n");
        return ReadResult::Error;
    }
    return ReadResult::Record;
}

WfbExtractStatus extract_wfb_payload(
    const uint8_t *frame,
    size_t frame_length,
    const uint8_t channel_bytes[4],
    WfbPayload *payload)
{
    if (frame_length <
        kWfbHeaderBytes + kWfbFcsBytes + sizeof(wblock_hdr_t)) {
        return WFB_EXTRACT_INVALID;
    }
    if (frame[0] != FRAME_TYPE_DATA || frame[1] != 0x01u) {
        return WFB_EXTRACT_INVALID;
    }
    if (frame[10] != frame[16] || frame[15] != frame[21]) {
        return WFB_EXTRACT_INVALID;
    }
    if (std::memcmp(frame + SRC_MAC_THIRD_BYTE, channel_bytes, 4) != 0 ||
        std::memcmp(frame + DST_MAC_THIRD_BYTE, channel_bytes, 4) != 0) {
        return WFB_EXTRACT_WRONG_CHANNEL;
    }

    const size_t payload_length =
        frame_length - kWfbHeaderBytes - kWfbFcsBytes;
    if (payload_length == 0 || payload_length > MAX_FORWARDER_PACKET_SIZE) {
        return WFB_EXTRACT_INVALID;
    }
    payload->data = frame + kWfbHeaderBytes;
    payload->length = payload_length;
    payload->packet_type = payload->data[0];
    if (payload->packet_type != WFB_PACKET_DATA &&
        payload->packet_type != WFB_PACKET_SESSION) {
        return WFB_EXTRACT_INVALID;
    }
    return WFB_EXTRACT_OK;
}

}  // namespace

// A single child of the viewer, before OMX starts. Only the paired
// camera is accepted. No paths, protocol or packet limits from argv.
extern "C" int openipc_wfb(const char *key, n3_wfb_meter *meter)
{
    std::setvbuf(stderr, nullptr, _IOLBF, 0);

    if (sodium_init() < 0) {
        std::fprintf(stderr, "WFB_BRIDGE: libsodium init failed\n");
        return 1;
    }

    bool failed = false;
    FFmpegVideo depacketizer(
        [&failed](const uint8_t *data, size_t length, uint32_t) {
            if (!failed && !write_access_unit(data, length)) failed = true;
        });

#if OPENIPC_DEBUG
    if (meter) depacketizer.measure_assembly(meter->assembly);
#endif
    av_log_set_level(AV_LOG_QUIET);
    if (!depacketizer.open()) {
        std::fprintf(stderr, "WFB_BRIDGE: FFmpeg RTP initialization failed\n");
        return 1;
    }
    const uint32_t channel_id =
        (kDefaultLinkId << 8) | kDefaultRadioPort;
    const uint32_t channel_id_be = htonl(channel_id);
    const uint8_t *channel_bytes =
        reinterpret_cast<const uint8_t *>(&channel_id_be);

    std::unique_ptr<BridgeAggregator> aggregator;
    try {
        aggregator = std::make_unique<BridgeAggregator>(
            key, channel_id, depacketizer);
    } catch (const std::exception &error) {
        std::fprintf(
            stderr,
            "WFB_BRIDGE: aggregator init failed: %s\n",
            error.what());
        return 1;
    }
    aggregator->set_block_timeout(1);

    uint64_t records = 0;
    std::vector<uint8_t> frame;
    // A live receiver may join between two session announcements. Retain
    // only bounded, channel-matched data until upstream accepts the first
    // session. The aggregator still authenticates every buffered packet.
    const auto pending_time = []() -> uint64_t {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    n3wf::SessionBuffer pending;
    int result = 0;
    while (!failed) {
        const auto status = read_record(stdin, records + 1, frame);
        if (status != ReadResult::Record) {
            if (status == ReadResult::Error) result = 1;
            break;
        }
        ++records;

        WfbPayload payload;
        const WfbExtractStatus extracted = extract_wfb_payload(
            frame.data(), frame.size(), channel_bytes, &payload);
        if (extracted != WFB_EXTRACT_OK) continue;
        if (payload.packet_type == WFB_PACKET_DATA && !aggregator->count_p_session) {
            pending.hold(payload.data, payload.length, pending_time());
            continue;
        }
        aggregator->submit(payload);
        if (pending.size() && aggregator->count_p_session) {
            pending.release(pending_time(), [&](const uint8_t *data, size_t n) {
                aggregator->submit({data, n, WFB_PACKET_DATA});
            });
        }
        n3_wfb_update(meter, aggregator->count_p_frags, aggregator->count_p_frags_lost);
#if OPENIPC_DEBUG
        const auto &video = depacketizer.stats();
        n3_wfb_totals(meter, aggregator->count_p_frags, aggregator->count_p_frags_lost,
                      aggregator->count_p_fec_recovered, aggregator->count_p_lost,
                      video.packets, video.lost_packets, video.gaps);
#endif
    }
    // Finish the last contiguous block before the viewer closes its pipe.
    if (!failed) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        aggregator->flush();
    }
    return result || failed || !depacketizer.stats().access_units;
}
