// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace n3test {

inline std::vector<uint8_t> make_rtp(
    uint16_t sequence,
    uint32_t timestamp,
    bool marker,
    const std::vector<uint8_t> &nal)
{
    std::vector<uint8_t> packet(12u + nal.size());
    packet[0] = 0x80u;
    packet[1] = static_cast<uint8_t>((marker ? 0x80u : 0u) | 97u);
    packet[2] = static_cast<uint8_t>(sequence >> 8);
    packet[3] = static_cast<uint8_t>(sequence);
    packet[4] = static_cast<uint8_t>(timestamp >> 24);
    packet[5] = static_cast<uint8_t>(timestamp >> 16);
    packet[6] = static_cast<uint8_t>(timestamp >> 8);
    packet[7] = static_cast<uint8_t>(timestamp);
    std::memcpy(packet.data() + 12u, nal.data(), nal.size());
    return packet;
}

// Locally generated solid gray, 1920x1080 at 60 Hz, 3 frames. libx265
// info=0:repeat-headers=1:keyint=30:bframes=0:pools=1:wpp=0. Keep the long
// emulation-prevention runs compact. These are complete, decodable NALs.
inline std::array<std::vector<uint8_t>, 6> main_gop()
{
    using Nal = std::vector<uint8_t>;
    const Nal vps = {0x40,1,0x0c,1,0xff,0xff,1,0x60,0,0,3,0,0x90,0,0,3,0,0,3,0,
                     0x7b,0x92,0x80,0x90};
    const Nal sps = {0x42,1,1,1,0x60,0,0,3,0,0x90,0,0,3,0,0,3,0,0x7b,0xa0,3,0xc0,0x80,
                     0x10,0xe5,0x96,0x4a,0x92,0x4c,0xaf,1,0x68,8,0,0,3,0,8,0,0,3,1,0xe0,0x40};
    const Nal pps = {0x44,1,0xc1,0x72,0xb4,0x22,0x40};
    Nal idr = {0x28,1,0xaf,0x0a,0x60,0xf9,0x72,0x39,0xd8,0xdc,
               0x2a,0xa1,0x19,0xc4,0x1e,0x80,0x72,0x8e,0x54,0xc8};
    for (unsigned i = 0; i < 173; ++i) idr.insert(idr.end(), {0,0,3});
    idr.insert(idr.end(), {0,0x0b,0x98});
    Nal p1 = {2,1,0xd0,9,0x7e,0x10,0xc6,0x14,0xc0,0xfa,0xc4,8};
    Nal p2 = {2,1,0xd0,0x11,0xff,0xd4,0x43,6,0x14,0x40,0xfa,0xc4,8};
    for (Nal *p : {&p1, &p2}) {
        for (unsigned i = 0; i < 6; ++i) p->insert(p->end(), {0,0,3});
        p->insert(p->end(), {0,0x3f,0x20});
    }
    return {vps, sps, pps, std::move(idr), std::move(p1), std::move(p2)};
}

} // namespace n3test
