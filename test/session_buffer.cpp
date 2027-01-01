// SPDX-License-Identifier: GPL-3.0-or-later
#include "wfb/session_buffer.h"
#include <cassert>

int main()
{
    n3wf::SessionBuffer queue;
    std::vector<uint8_t> out;
    auto receive = [&](const uint8_t *data, size_t n) {
        assert(n == 1);
        out.push_back(*data);
    };

    // The admission window spans the wrap of a 32-bit microsecond clock.
    constexpr uint64_t start = (uint64_t{1} << 32) - 25000;
    uint8_t packet = 1;
    queue.hold(&packet, 1, start);
    packet = 2;
    queue.hold(&packet, 1, start + 1);
    packet = 3;
    queue.hold(&packet, 1, start + 50000);
    queue.release(start + 50001, receive);
    assert((out == std::vector<uint8_t>{2, 3}));
    assert(queue.size() == 0);

    // No stale packet may survive a quiet interval or an oversized burst.
    out.clear();
    queue.hold(&packet, 1, start + 60000);
    queue.release(start + 1000000, receive);
    assert(out.empty());
    for (unsigned i = 0; i < 1026; ++i) {
        packet = static_cast<uint8_t>(i);
        queue.hold(&packet, 1, start + 1000000);
    }
    assert(queue.size() == 1024);
    queue.release(start + 1000001, receive);
    assert(out.size() == 1024 && out.front() == 2 && out.back() == 1);
}
