// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstring>
#include <functional>
#include <utility>
#include <vector>
#include <cstdint>
#include <memory>
#include <new>
#include "timing.h"
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
#include "n3_live_au.h"
}

namespace n3wf {

using AccessUnitCallback = std::function<void(const uint8_t *, size_t, uint32_t)>;

struct HevcRtpStats {
#if OPENIPC_DEBUG
    uint64_t packets = 0, gaps = 0, lost_packets = 0;
#endif
    uint64_t access_units = 0;
};

// WFB delivers ordered datagrams. Use the FFmpeg SDP demuxer in memory.
// The SDP is constant. There is no socket, URL input or return channel.
class FFmpegRtp {
    static constexpr char sdp[] =
        "v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=OpenIPC\r\n"
        "c=IN IP4 127.0.0.1\r\nt=0 0\r\nm=video 5000 RTP/AVP 97\r\n"
        "a=rtpmap:97 H265/90000\r\n";
    AVFormatContext *format_ = nullptr;
    AVIOContext *io_ = nullptr;
    AVPacket *packet_ = nullptr;
    const uint8_t *input_ = nullptr;
    size_t length_ = 0;
    bool header_ = true;

    // FFmpeg periodically writes an RTCP receiver report on the custom
    // transport. Absorb it locally. No outgoing data or socket is needed.
    static int discard(void *, const uint8_t *, int size) { return size; }

    static int read(void *opaque, uint8_t *buf, int size)
    {
        auto &self = *static_cast<FFmpegRtp *>(opaque);
        if (!self.length_) return self.header_ ? AVERROR_EOF : AVERROR(EAGAIN);
        if (size < 0 || self.length_ > static_cast<size_t>(size)) return AVERROR(EINVAL);
        auto n = self.length_;
        std::memcpy(buf, self.input_, n);
        self.length_ = 0;
        return static_cast<int>(n);
    }

public:
    FFmpegRtp() = default;
    FFmpegRtp(const FFmpegRtp &) = delete;
    FFmpegRtp &operator=(const FFmpegRtp &) = delete;
    ~FFmpegRtp()
    {
        av_packet_free(&packet_);
        avformat_close_input(&format_);
        if (io_) av_freep(&io_->buffer);
        avio_context_free(&io_);
    }

    bool open()
    {
        auto *type = av_find_input_format("sdp");
        if (!type || !(packet_ = av_packet_alloc()) || !(format_ = avformat_alloc_context()))
            return false;
        auto *buffer = static_cast<uint8_t *>(av_malloc(4096));
        if (!buffer) return false;
        io_ = avio_alloc_context(buffer, 4096, 0, this, read, nullptr, nullptr);
        if (!io_) {
            av_free(buffer);
            return false;
        }
        input_ = reinterpret_cast<const uint8_t *>(sdp);
        length_ = sizeof(sdp) - 1;
        format_->pb = io_;
        format_->max_delay = 0;
        // Emit the depacketized bytes immediately. Waiting for the next HEVC
        // slice to delimit this one adds one frame of latency on a live link.
        format_->flags |= AVFMT_FLAG_CUSTOM_IO | AVFMT_FLAG_NONBLOCK | AVFMT_FLAG_NOBUFFER |
                          AVFMT_FLAG_NOPARSE | AVFMT_FLAG_NOFILLIN;
        AVDictionary *opts = nullptr;
        bool ok = av_dict_set(&opts, "sdp_flags", "custom_io", 0) >= 0 &&
                  av_dict_set(&opts, "protocol_whitelist", "none", 0) >= 0 &&
                  av_dict_set(&opts, "reorder_queue_size", "0", 0) >= 0 &&
                  avformat_open_input(&format_, nullptr, type, &opts) >= 0 &&
                  !av_dict_count(opts) && format_->nb_streams == 1 &&
                  format_->streams[0]->codecpar->codec_id == AV_CODEC_ID_HEVC;
        av_dict_free(&opts);
        if (!ok) return false;
        // SDP uses a read-only AVIO. RTP custom IO is duplex. In duplex
        // mode avio_read_partial calls read() once per datagram and RTCP
        // has its own bounded output buffer, even on a receive-only link.
        auto *output = static_cast<uint8_t *>(av_malloc(4096));
        if (!output) return false;
        auto *transport = avio_alloc_context(output, 4096, 1, this, read, discard, nullptr);
        if (!transport) {
            av_free(output);
            return false;
        }
        av_freep(&io_->buffer);
        avio_context_free(&io_);
        format_->pb = io_ = transport;
        header_ = false;
        return true;
    }

    const AVPacket *depay(const uint8_t *rtp, size_t size)
    {
        av_packet_unref(packet_);
        input_ = rtp;
        length_ = size;
        io_->eof_reached = io_->error = 0;
        int rc = av_read_frame(format_, packet_);
        input_ = nullptr;
        length_ = 0;
        return rc >= 0 && packet_->size > 0 && !(packet_->flags & AV_PKT_FLAG_CORRUPT)
            ? packet_ : nullptr;
    }
};

// Only bridge the RTP marker to the existing parameterized N3 hardware
// input. Never edit a slice or submit part of a damaged picture.
class FFmpegVideo {
    static constexpr uint16_t max_dropout = 3000; // RFC 3550, FFmpeg rtpdec.c
    std::unique_ptr<FFmpegRtp> demux_;
    uint16_t last_seq_ = 0;
    HevcRtpStats stats_;
    AccessUnitCallback output_;
    std::vector<uint8_t> au_, config_;
    uint32_t source_ = 0, timestamp_ = 0;
    bool have_seq_ = false, damaged_ = false, active_ = false;
    bool prefix_ = false, key_ = false;
    bool can_reopen_ = false;
#if OPENIPC_DEBUG
    timing_histogram *assembly_ = nullptr;
    uint64_t first_us_ = 0;
#endif
    static constexpr size_t limit = 1024u * 1024u;

    // This OpenIPC sender sometimes wraps a single TRAIL slice at its
    // packetization boundary as an FU with S=E=1. RFC 7798 4.4.3 forbids
    // that shape. Only normalize a standalone, marked, consecutive packet
    // in an already synchronized stream. Never invent a fragment or touch
    // the slice payload. FFmpeg and nir_live_hevc still validate the result.
    bool one_slice(const uint8_t *p, size_t size, uint16_t delta, uint32_t src, uint32_t ts) const
    {
        if (size < 1213 || size > 1215 || p[0] != 0x80 || p[1] != (128 | 97) ||
            p[12] != (49 << 1) || p[13] != 1 || (p[14] & 0xfe) != 0xc0 ||
            !(p[15] & 0x80) || active_ || !have_seq_ || delta != 1 ||
            source_ != src || config_.empty()) return false;
        const uint32_t step = ts - timestamp_;
        if (!step || step >= 0x80000000u) return false;
        // An RTP NAL payload may not contain a second Annex-B start code.
        for (size_t i = 17; i < size; ++i)
            if (p[i] == 1 && !p[i - 1] && !p[i - 2]) return false;
        return true;
    }

    void clear()
    {
        au_.clear();
        damaged_ = active_ = prefix_ = key_ = false;
    }

    void reset()
    {
        clear();
        config_.clear();
        have_seq_ = false;
    }

    void drop()
    {
        // Never keep parameter sets from a damaged random-access picture.
        if (prefix_ || key_) config_.clear();
        clear();
    }

    void finish()
    {
        int irap = 0;
        if (damaged_ || au_.empty() || !nir_live_hevc(au_.data(), au_.size(), &irap) ||
            (!irap && (config_.empty() || prefix_))) {
            drop();
            return;
        }
        if (irap) {
            const auto bytes = nir_hevc_config_bytes(au_.data(), au_.size());
            if (!prefix_ || !bytes || bytes > 65536) {
                drop();
                return;
            }
            config_.assign(au_.begin(), au_.begin() + bytes);
            can_reopen_ = true;
        }
        ++stats_.access_units;
#if OPENIPC_DEBUG
        uint64_t end = timing_us();
        if (assembly_ && first_us_ && end >= first_us_)
            timing_add(assembly_, end - first_us_);
#endif
        output_(au_.data(), au_.size(), timestamp_);
        clear();
    }

public:
    explicit FFmpegVideo(AccessUnitCallback cb) : output_(std::move(cb)) {}
#if OPENIPC_DEBUG
    void measure_assembly(timing_histogram &out) { assembly_ = &out; }
#endif

    bool open()
    {
        // AVIO's callbacks refer to the demuxer by address. Only replace
        // a working context after the new one has accepted the fixed SDP.
        std::unique_ptr<FFmpegRtp> next(new (std::nothrow) FFmpegRtp);
        if (!next || !next->open()) return false;
        demux_.swap(next);
        return true;
    }
    const HevcRtpStats &stats() const { return stats_; }

    void feed(const uint8_t *rtp, size_t size)
    {
#if OPENIPC_DEBUG
        ++stats_.packets;
#endif
        if (!rtp || size < 14 || size > 4096 || (rtp[0] >> 6) != 2) {
            // A packet without a usable RTP header can invalidate a
            // partial picture, but cannot belong to a future one.
            if (active_) damaged_ = true;
            return;
        }
        if ((rtp[1] & 127) != 97) return;
        const uint32_t src = AV_RB32(rtp + 8), ts = AV_RB32(rtp + 4);
        const uint16_t seq = AV_RB16(rtp + 2);
        const uint16_t diff = seq - last_seq_;
        const bool single = one_slice(rtp, size, diff, src, ts);
        if (have_seq_ && src != source_) reset();
        if (have_seq_) {
            if (!diff) return;
            if (diff != 1) {
#if OPENIPC_DEBUG
                ++stats_.gaps;
                stats_.lost_packets += diff < 32768 ? diff - 1 : 1;
#endif
                if (diff >= max_dropout) reset();
                else if (active_) damaged_ = true;
            }
        }
        // A new camera or a long outage can start with the first VPS of
        // an intact IRAP. Stale RTP statistics would reject just this
        // packet as a sequence jump, costing a full GOP. Only re-open
        // once per synchronized run. A silent link does no extra work.
        if (!have_seq_ && can_reopen_ && (src != source_ || diff >= max_dropout)) {
            can_reopen_ = false;
            (void)open(); // A failed refresh preserves the current demuxer.
        }
        source_ = src;
        last_seq_ = seq;
        have_seq_ = true;
        if (active_ && ts != timestamp_) drop();
        if (!active_) {
            active_ = true;
#if OPENIPC_DEBUG
            first_us_ = timing_us();
#endif
            timestamp_ = ts;
        }
        uint8_t normalized[1214];
        if (single) {
            std::memcpy(normalized, rtp, 12);
            normalized[12] = static_cast<uint8_t>((rtp[14] & 63) << 1);
            normalized[13] = rtp[13];
            std::memcpy(normalized + 14, rtp + 15, size - 15);
        }
        const auto *p = single ? demux_->depay(normalized, size - 1) : demux_->depay(rtp, size);
        if (!p) {
            damaged_ = true;
        } else if (!damaged_) {
            const auto *b = p->data;
            const size_t n = p->size;
            const bool start = n >= 6 && AV_RB32(b) == 1;
            if (start) {
                const unsigned type = (b[4] >> 1) & 63;
                if (type == 32 && au_.empty()) prefix_ = true;
                if (type >= 16 && type <= 21) key_ = true;
            }
            if (au_.empty()) {
                if (!start) damaged_ = true;
                else if (!prefix_) au_ = config_;
            }
            if (n > limit - au_.size()) damaged_ = true;
            if (!damaged_) au_.insert(au_.end(), b, b + n);
        }
        if (rtp[1] & 128) finish();
    }
};

} // namespace n3wf
