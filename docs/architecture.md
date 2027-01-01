# How OpenIPC runs on N3

Start at [mod.json](../mod.json). A release contains one UI library (`openipc.so`), one hidden executable (`bin/viewer`), five generated radio assets, an aircraft icon and two license files. Tinkerglass manages their installation and removal. The hidden executable is the worker launched after a confirmed selection. There is no independent startup entry.

## Follow a selection

1. [openipc.c](../preload/openipc.c) extends the stock aircraft list through Tinkerglass symbol interposition. It delegates stock items to the next provider. [tile.c](../preload/tile.c) creates the additional item using a 200 × 120 RGBA bitmap. The mod checks the menu ABI before enabling the entry.
2. [launch.c](../preload/launch.c) handles confirmation, prepares a session and requests the viewer through the core menu. The UI process never runs the DSP loader or decoder. [session.h](../include/session.h) ties each launch to the menu PID, channel and a monotonic selection token. A stale viewer cannot claim the next session.
3. [viewer.c](../viewer/viewer.c) starts the receiver supervisor and WFB receiver in children. The video path opens only after the first validated picture. [service.c](../radio/service.c) checks the N3 model, build, UI health, unused video plane, session, pairing file and image fingerprints. It holds the receiver lock across the worker's lifetime and return to DJI.
4. [tg_view.c](../viewer/tg_view.c) reports **advancing VIDEO0 counters**. [video_model.c](../preload/video_model.c) applies liveview state on the stock UI thread. [connection_ui.c](../preload/connection_ui.c) binds the selection, connection text and Status item. The quality indicator comes from WFB fragment counters. The bitrate comes from submitted HEVC bytes. Neither measurement indicates flight readiness.
5. A signal outage ages out video readiness while leaving the selection in place. [transmission.c](../preload/transmission.c) and [rx_settings.c](../preload/rx_settings.c) apply a confirmed change without another aircraft selection. [return.c](../preload/return.c) coordinates the DJI switch with receiver shutdown and restoration of the stock receiver path.

## Follow a frame

```text
N3 ANT2 + ANT3
    │
    ▼
RXDFE sample ring → CEVA DSP → M7 → internal USB → A55
                                                    │
                                   checked 802.11 frames
                                                    ▼
                                      wfb-ng → FFmpeg
                                                    │
                                    complete HEVC pictures
                                                    ▼
                                  VC8000D → DJI VIDEO0
```

| Stage | Responsibility |
| --- | --- |
| [DSP](../radio/dsp/assemble.py) | The resident scheduler reads the RXDFE write cursor, validates the read, and processes complete sample blocks. The M7 provides timing and completion acknowledgements. |
| [M7](../radio/ap_rx.h) | Streams bounded records to the A55. [wire.h](../radio/wire.h) defines the two record layouts. |
| [A55](../radio/input.c) | Maintains up to 24 asynchronous USB requests. A bounded worker queue performs LDPC decoding and checks the frame checksum, then retires frames in order. |
| [WFB](../viewer/wfb/receiver.cpp) | Filters the link ID and radio port. Upstream wfb-ng authenticates the session and data, corrects erasures and orders packets. The queue before the first session announcement holds at most 1,024 packets for up to 50 ms. |
| [RTP](../viewer/wfb/ffmpeg_rtp.h) | FFmpeg receives in-memory RTP through custom AVIO. A complete random-access picture establishes the HEVC parameters. A damaged picture is discarded. |
| [Decoder](../viewer/hevc.c) | [n3_live_au.c](../viewer/n3_live_au.c) bounds the input queue and trims to a verified random-access picture under pressure. The stock OMX decoder tunnels its output directly to the renderer. The codec's optional debug callbacks discard dump requests. |

### Why the two widths differ

For **HT20**, ANT2 and ANT3 observe the same channel. CEVA combines the branches, demaps the frame and transfers soft decisions to two A55 decoding workers. For **HT40**, the front end tunes two adjacent halves. CEVA preserves both projections for the [wide-channel decoder](../radio/ht40.c) and the A55 uses three workers. HT40 trades receive diversity for bandwidth. A successful build verifies the image and transfer layout. Measuring receiver performance requires hardware.

### Reading the DSP sources

The Python files in [radio/dsp](../radio/dsp) run **at build time**. They emit CEVA instructions through the pinned OpenOFDM assembler. Python never runs on the goggles.

- `assemble.py` fixes the image layout and checks bootstrap execution. `layout.py` defines working memory, constant tables and shared state. These addresses also appear in the [M7 contract](../radio/ceva.h).
- `resident.py` schedules bounded work. `direct.py` samples the hardware cursor. `ingest.py` and `rate.py` read and resample the input.
- `scan.py` and `window.py` find preambles and join blocks. `header.py` identifies frame parameters before payload processing.
- `phy.py` schedules the payload work. `carrier.py` corrects frequency and phase, `mrc.py` combines branches, and `demap.py` produces soft decisions. `handoff.py` exports them to the A55. `ht40.py` handles split-channel input.
- `selftest.py` checks locally generated signals at startup. The DSP's LDPC and checksum code remains necessary for this check even though live frames finish on the A55.

## Recovery while watching

The M7 acknowledges a CEVA result after copying it on HT20 or after USB releases the shared buffer on HT40. The DSP keeps both the published result and any completed internal result intact while it waits. It can continue acquiring samples and use two existing snapshot slots. A long delay can still cost packets once those slots fill.

The original 4,096-loop threshold now increments `ack_long`. A separate limit of 16,640,000 M7 cycle-counter ticks bounds a live but delayed acknowledgement. The firmware checks elapsed ticks across counter wrap, checks a stalled heartbeat independently and reports an impossible forward sequence as `BAD_ACK`. The host never retries that error in place.

After a validated final report for `NO_ACK` or a stalled sample ring, [service.c](../radio/service.c) can restart the DSP once per minute without closing the WFB pipe or video session. It first drains the decoder workers and releases the USB transfers. The selected viewer and receiver session must still match. Cancellation, malformed transfers, USB failure and unsuccessful recovery retain the full supervisor path.

`radio.report` records peak ACK and USB waits in ticks and whether this reception used the recovery path. `recovery.report` measures time from the restart and from the previous final report to the first transfer. Kind 1 is a receiver packet and kind 2 is a progress message. Neither timing measures when a new frame reached the screen.

## Hardware and storage boundaries

The [OpenOFDM patch](../radio/openofdm.patch) applies only to build-directory copies. It adds the stream command, 30.72 MS/s sampling, split-channel tuning and selection of the compressed DSP image. The upstream loader temporarily suspends the stock SDR service, reinitializes the receiver path and loads the OpenOFDM image in RAM. The mod leaves the menu process and pairing settings unchanged and does not write directly to system partitions.

The supervisor allows 45 seconds for startup, then requires worker progress within 4.5 seconds. Progress is independent of receiving a usable video packet. On timeout or cancellation it terminates its own child, allows 1.8 seconds for shutdown, and asks OpenOFDM to restore the stock receiver path if needed. These limits bound a failed worker. They do not impose a viewing duration or guarantee hardware recovery.

| Location managed by Tinkerglass | Contents |
| --- | --- |
| Mod configuration | `openipc.conf` with channel group, primary channel and width. An older `rx.channel` setting can be migrated. |
| Mod data directory | The SDK uploads `gs.import`. [key_import.h](../preload/key_import.h) validates the pairing file before installing `gs.key`. The directory mode is 0700 and the final file mode is 0600. |
| Mod run directory | `viewer.state`, `rf.lock` and bounded summaries for session, receiver, recovery, WFB and video. Each summary keeps one preceding copy. No receiver sample snapshots, pairing files or video are logged by these summaries. |

## Native recording and playback

[recorder.c](../preload/recorder.c) forwards manual Quick Bar requests to the DJI recorder (ID 0) only with fresh video and a verified writable microSD target. The stock media service chooses the file and publishes it to the album.

[find.c](../preload/find.c) uses the separate DJI Find My Drone recorder (ID 1). **Starting it can replace the previous rescue clip.** The observer requires two seconds of advancing panel video from one OpenIPC session on the FPV page. The mod supplies that evidence only to the stock background task's periodic source check for a recording it started. It leaves explicit stop requests and recordings started by DJI alone. The firmware-specific page flag is read-only. No flight or motor state is set.

The observer checks time since the last measured frame. A break of 400 ms invalidates the run. Opening the main menu also leaves the stock FPV page, even though VIDEO0 can keep advancing beneath it. Returning to FPV starts another two-second check. An explicit stop on the same uninterrupted page takes precedence.

Switching to another channel, returning to DJI or opening the local player drains the recorder before releasing VIDEO0. [playback.c](../preload/playback.c) resumes the stock page's original Start action. DJI owns storage, retention, file selection and playback. The mod never opens a clip or maintains a second cache.
