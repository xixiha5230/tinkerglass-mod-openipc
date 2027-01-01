// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef N3_WFB_SESSION_BUFFER_H
#define N3_WFB_SESSION_BUFFER_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace n3wf {

// Packets held while joining a broadcast can be much older than the first
// decodable picture appears to the player. Keep a short tail for a frame
// straddling the announcement. Expire old data before releasing it to WFB-ng.
class SessionBuffer {
    struct Packet {
        uint64_t received_us;
        std::vector<uint8_t> bytes;
    };
    std::deque<Packet> queue_;
    static constexpr size_t packet_limit = 1024;
    static constexpr uint64_t max_age_us = 50000; // Three 60 Hz intervals.

    void expire(uint64_t now)
    {
        while (!queue_.empty() && now - queue_.front().received_us > max_age_us) {
            queue_.pop_front();
        }
    }

public:
    size_t size() const { return queue_.size(); }

    void hold(const uint8_t *data, size_t n, uint64_t now)
    {
        expire(now);
        if (queue_.size() == packet_limit) queue_.pop_front();
        queue_.push_back({now, {data, data + n}});
    }

    template<typename Submit>
    void release(uint64_t now, Submit submit)
    {
        // A long idle period may end with a session packet and no new data.
        expire(now);
        for (const auto &packet : queue_) {
            submit(packet.bytes.data(), packet.bytes.size());
        }
        queue_.clear();
    }
};

} // namespace n3wf
#endif
