# OpenIPC signal loss and Find My Drone playback on N3

[简体中文](bench-v0.4.22.zh-CN.md) · [How to repeat the measurements](../CONTRIBUTING.md#measure-a-stationary-n3-session)

**Stationary bench, 2027-01-01.** We opened **Settings → Safety → Find My Drone** from OpenIPC **seven times in seven attempts**. A 27-second clip played to the end with the transmitter still off and the goggles on the original channel. We counted one additional playback after switching back to DJI separately.

We used one DJI Goggles N3 (zv300) with firmware `01.00.0900` and Tinkerglass `0.5.0-dev-dd6a418`. The SHA-256 hashes of the installed menu module and viewer matched the corresponding files in the [v0.4.22 release](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/tag/v0.4.22). A standalone OpenIPC transmitter sent HEVC 1080p60 on channel 161 (5805 MHz) at 20 MHz. The aircraft stayed off.

## Two transmitter power cuts

1. **Play while power is off.** We stayed on channel 161, turned off the transmitter and played a 27-second clip to the end. We exited playback before restoring power. From the first observed incoming data, we measured about 1.0 second to the first live frame sample and 1.5 seconds to `ready=1`. We sampled about every 0.5 seconds.
2. **Allow automatic recovery.** We turned the transmitter off for about ten seconds and left the goggles untouched. The same viewer resumed live video and background recording restarted. The frame counter took about 33.5 seconds to advance again, including time without power, transmitter startup and reacquisition. Only then did we switch to channel 149 with no signal for playback 2. The player showed 28 seconds. Pause and resume worked.

## Signal loss by retuning

For playbacks 3–6 we switched from channel 161 to channel 149 with no signal. All four clips played to the end. We timed the latest recording from a successful recorder start to the stop request. We estimated pauses from consecutive unchanged frame counts, excluding the final still frame.

| Playback | Latest recording interval | Duration shown | Longest observed pause mid-clip |
| --- | ---: | ---: | ---: |
| 3 | 22.6 s | 27 s | None observed |
| 4 | 8.8 s | 28 s | About 2.5 s |
| 5 | 17.2 s | 29 s | About 1.0 s |
| 6 | 5.8 s | 27 s | None observed |

The displayed duration alone cannot establish when each frame was recorded. Across five returns from channel 149 to 161, the median time from channel confirmation to the first live and ready sample was 7.38 seconds. The range was 7.01 to 8.62 seconds, including viewer startup.

## Two 30-minute runs

- **Run 1 included intermittent antenna obstruction and 901 display samples at two-second intervals.** We saw one `ready=0` sample about 20 minutes 52 seconds in. The live samples bracketing it were about four seconds apart. The viewer stayed running and background recording resumed automatically. The display frame counter advanced by 107,940 from first to last sample, averaging 59.97 per second. We then selected channel 149 for playback 7. We restored the channel 161 setting during the 29-second clip. The player kept control through the end. Live video and background recording resumed after we exited.
- **Run 2 sampled state every five seconds without reading the display driver.** All 361 samples showed the same viewer, video ready and the media service running. Short stalls between polls can go undetected. Switching back to DJI O4 Air Unit took about 3.71 seconds to report ready. A 28-second clip played to the end through the stock menu and we exited normally. The OpenIPC configuration checksum matched the pre-test value.

The following counters cover **full receiver sessions**, which extend beyond the 30-minute windows. The display driver and RTP sequence tracker count different events.

| Metric | Run 1 | Run 2 |
| --- | ---: | ---: |
| Receiver runtime | 1,887 s | 1,879 s |
| Missing WFB fragments / total fragments | 6,612 / 1,338,396 | 1,153 / 1,332,312 |
| Unrepaired WFB fragments | 1,167 | 0 |
| Estimated packet loss from RTP sequence numbers | 1,167 | 0 |
| Receiver queue full events | 0 | 0 |
| Display driver drop counter increase | 600 | 1,080 |
| Viewer exit code | 0 | 0 |

## Scope

With storage shared over USB, the goggles showed `No Storage`. Tapping Record in the Quick Bar left background recording running and did not start manual recording. This bench session did not test microSD writes with USB disconnected, 40 MHz reception, glass-to-glass latency or flight.
