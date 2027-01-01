/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "n3_live_au.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* HEVC parameter sets from a locally generated 1920x1080 solid gray Main
 * fixture. The slice prefixes below exercise framing only. No HAL calls. */
static const uint8_t config[] = {
    0,0,0,1, 0x40,1,0x0c,1,0xff,0xff,1,0x60,0,0,3,0,0x90,0,0,3,0,0,3,0,0x78,0x92,0x80,0x90,
    0,0,1, 0x42,1,1,1,0x60,0,0,3,0,0x90,0,0,3,0,0,3,0,0x78,0xa0,3,0xc0,0x80,0x10,
    0xe5,0x96,0x4a,0x92,0x4c,0xaf,1,0x68,8,0,0,3,0,8,0,0,3,0,0xf0,0x40,
    0,0,0,1, 0x44,1,0xc1,0x72,0xb4,0x62,0x40
};
static const uint8_t idr[] = {0,0,1,0x28,1,0xaf,8,0x42};
static const uint8_t inter[] = {0,0,1,2,1,0xd0,9,0x7e};
static uint8_t storage[256];
static volatile sig_atomic_t stop;

static void write_au(int fd, const uint8_t *slice)
{
    const uint8_t header[] = {sizeof config + sizeof idr, 0, 0, 0};
    assert(write(fd, header, sizeof header) == sizeof header);
    assert(write(fd, config, sizeof config) == sizeof config);
    assert(write(fd, slice, sizeof idr) == sizeof idr);
}

static void test_format(void)
{
    uint8_t data[256];
    const size_t size = sizeof config + sizeof idr;
    memcpy(data, config, sizeof config);
    memcpy(data + sizeof config, idr, sizeof idr);
    int kind;
    assert(nir_live_hevc(data, size, &kind) && kind);
    assert(!nir_live_hevc(data, sizeof config, &kind));
    assert(!nir_live_hevc(idr, sizeof idr, &kind));
    assert(!nir_live_hevc(data + 5, size - 5, &kind));
    memcpy(data + size, inter, sizeof inter);
    assert(!nir_live_hevc(data, size + sizeof inter, &kind));
    data[sizeof config + 4] = 0;
    assert(!nir_live_hevc(data, size, &kind)); /* temporal_id_plus1 */
    memcpy(data + sizeof config, inter, sizeof inter);
    assert(nir_live_hevc(data, size, &kind) && !kind);
    data[sizeof config + 5] = 0xa0;
    assert(!nir_live_hevc(data, size, &kind)); /* wrong PPS ID */
    memcpy(data + sizeof config, idr, sizeof idr);
    data[51] ^= 1;
    assert(!nir_live_hevc(data, size, &kind)); /* SPS dimensions */
}

typedef struct {
    unsigned calls;
    int fail;
} mock_t;

static int mock_submit(void *opaque, const uint8_t *data, uint32_t length)
{
    mock_t *mock = opaque;
    assert(data == storage && length == sizeof config + sizeof idr);
    if (mock->fail) return mock->fail;
    const uint8_t sequence[] = {0x28, 2, 0x28, 2};
    assert(mock->calls < sizeof sequence);
    assert(data[sizeof config + 3] == sequence[mock->calls]);
    return ++mock->calls == 2;
}

static void test_backpressure(void)
{
    int fds[2];
    assert(pipe(fds) == 0);
    write_au(fds[1], idr);
    for (int i = 0; i < 3; ++i) write_au(fds[1], inter);
    write_au(fds[1], idr);
    write_au(fds[1], inter);
    close(fds[1]);
    nir_live_t live;
    mock_t mock = {0};
    assert(!nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 1000, 200));
    assert(!nir_live_drain(&live, mock_submit, &mock));
    assert(live.delivered == 3 && mock.calls == 4);
#if OPENIPC_DEBUG
    assert(live.records == 6 && live.busy == 1 && live.skipped == 2 && live.restarts == 1);
    assert(live.bytes == 6 * (sizeof config + sizeof idr));
#endif
    close(fds[0]);
}

static int queued_submit(void *opaque, const uint8_t *data, uint32_t length)
{
    mock_t *mock = opaque;
    assert(data != storage && length == sizeof config + sizeof idr);
    assert(!memcmp(data, config, sizeof config));
    assert(!memcmp(data + sizeof config, mock->calls ? inter : idr, sizeof idr));
    ++mock->calls;
    return mock->fail;
}

/* Drain the pipe before starting the simulated HAL. The last inter AU acts
 * as a fence, since the preceding IRAP must already be queued by then. */
static void wait_reader(int fd)
{
    for (unsigned i = 0; i < 2000; ++i) {
        int available = -1;
        assert(!ioctl(fd, FIONREAD, &available));
        if (!available) return;
        const struct timespec pause = {.tv_nsec = 1000000};
        nanosleep(&pause, NULL);
    }
    assert(0 && "prefetch reader stalled");
}


static void test_prefetch(void)
{
    int fds[2];
    nir_live_t live = {0};
    assert(nir_live_prefetch(&live) == NIR_LIVE_NO_IRAP);
    for (unsigned count = 0; count <= 60; count += 30) {
        assert(!pipe(fds));
        write_au(fds[1], idr);
        assert(!nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 3000, 2000));
        assert(!nir_live_prefetch(&live));
        assert(nir_live_prefetch(&live) != NIR_LIVE_OK);
        for (unsigned i = 0; i < count; ++i) write_au(fds[1], inter);
        if (count) write_au(fds[1], idr);
        write_au(fds[1], inter);
        close(fds[1]);
        wait_reader(fds[0]);
        mock_t mock = {0};
        assert(!nir_live_drain(&live, queued_submit, &mock));
        assert(mock.calls == 2 && !live.queue && live.delivered == 2);
#if OPENIPC_DEBUG
        assert(live.queued_at_us > 0);
        assert(live.trimmed == (count ? count + 1 : 0) && live.skipped == live.trimmed);
        assert(live.records == live.delivered + live.skipped && live.busy == 0);
        assert(live.peak_records <= 32 && live.peak_bytes <= 2 * 1024 * 1024);
        if (count > 32) assert(live.peak_records == 32);
#endif
        close(fds[0]);
    }

    /* Sink failure must cancel a reader even with the upstream end open. */
    assert(!pipe(fds));
    write_au(fds[1], idr);
    assert(!nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 3000, 2000));
    assert(!nir_live_prefetch(&live));
    mock_t failing = {.fail = -1};
    assert(nir_live_drain(&live, queued_submit, &failing) == NIR_LIVE_SINK_ERROR);
    assert(!live.queue && failing.calls == 1);
    close(fds[0]);
    close(fds[1]);

    assert(!pipe(fds));
    write_au(fds[1], idr);
    assert(!nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 3000, 2000));
    assert(!nir_live_prefetch(&live));
    assert(write(fds[1], "\x02\x00\x00\x00\x01", 5) == 5);
    close(fds[1]);
    mock_t ok = {0};
    assert(nir_live_drain(&live, queued_submit, &ok) == NIR_LIVE_TRUNCATED);
    assert(!live.queue);
    close(fds[0]);
}

static void test_byte_budget(void)
{
    static uint8_t large[1 << 20];
    static uint8_t payload[1 << 20];
    memset(payload, 0x55, sizeof payload);
    memcpy(payload, config, sizeof config);
    memcpy(payload + sizeof config, inter, sizeof inter);
    int fds[2];
    assert(!pipe(fds));
    write_au(fds[1], idr);
    nir_live_t live;
    assert(!nir_live_prime(&live, fds[0], large, sizeof large, &stop, 5000, 3000));
    assert(!nir_live_prefetch(&live));
    for (unsigned index = 0; index < 2; ++index) {
        const uint8_t header[4] = {0, 0, 16, 0};
        assert(write(fds[1], header, sizeof header) == sizeof header);
        for (size_t offset = 0; offset < sizeof payload; offset += 4096)
            assert(write(fds[1], payload + offset, 4096) == 4096);
    }
    write_au(fds[1], inter);
    write_au(fds[1], idr);
    write_au(fds[1], inter);
    close(fds[1]);
    wait_reader(fds[0]);
    mock_t mock = {0};
    assert(!nir_live_drain(&live, queued_submit, &mock));
    assert(live.delivered == 2 && mock.calls == 2);
#if OPENIPC_DEBUG
    assert(live.peak_records == 2 && live.peak_bytes == sizeof payload + sizeof config + sizeof idr);
    assert(live.records == 6 && live.trimmed == 4);
#endif
    close(fds[0]);
}

static void test_errors(void)
{
    int fds[2];
    nir_live_t live;
    assert(pipe(fds) == 0);
    write_au(fds[1], inter);
    assert(nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 1000, 200)
           == NIR_LIVE_NO_IRAP);
    assert(write(fds[1], "\x10", 1) == 1);
    assert(nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 10, 15)
           == NIR_LIVE_TIMEOUT);
    assert(write(fds[1], "\xff\xff\xff\xff", 4) == 4);
    assert(nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 1000, 200)
           == NIR_LIVE_SIZE);
    for (int fail = -1; fail <= 1; fail += 2) {
        write_au(fds[1], idr);
        assert(!nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 1000, 200));
        mock_t mock = {.fail = fail};
        if (fail > 0) close(fds[1]);
        assert(nir_live_drain(&live, mock_submit, &mock) == NIR_LIVE_SINK_ERROR);
    }
    close(fds[0]);
    assert(pipe(fds) == 0);
    write_au(fds[1], idr);
    assert(write(fds[1], "\x04\x00\x00\x00\x00", 5) == 5);
    close(fds[1]);
    assert(!nir_live_prime(&live, fds[0], storage, sizeof storage, &stop, 1000, 200));
    mock_t mock = {0};
    assert(nir_live_drain(&live, mock_submit, &mock) == NIR_LIVE_TRUNCATED);
    assert(live.delivered == 1);
    close(fds[0]);
}

int main(void)
{
    test_format();
    test_backpressure();
    test_prefetch();
    test_byte_budget();
    test_errors();
    puts("live HEVC format, timeout, backpressure and IRAP recovery: PASS");
    return 0;
}
