# How OpenIPC runs on N3

Start at [mod.json](../mod.json). A release contains one UI library (`openipc.so`), one hidden executable (`bin/viewer`), five generated radio assets, an aircraft icon and two license files. Tinkerglass manages their installation and removal. The hidden executable is the worker launched after a confirmed selection. There is no independent startup entry.

## Firmware and installation layout

[The device check](../include/n3_firmware.h) matches the N3 model, DJI firmware and incremental build together. It runs before installing the menu entry, starting the receiver and opening the decoder. The accepted pairs are 01.00.0900 (29024) and 01.00.1500 (41539).

Tinkerglass can use either installation layout on 01.00.0900. [The receiver](../radio/receiver_assets.h) matches the running viewer's device and inode to the flat executable or to the viewer in the active versioned tree. It opens the asset directory relative to that installation and verifies all five radio images before using them. A missing or mismatched tree stops startup, even when another installation still has assets on disk.

## Sharing the stock menu

Analog and OpenIPC both extend the Status menu, aircraft selection and Quick Bar. When OpenIPC calls `tg_sym_next`, it identifies the current provider using the address of its own handler. If that address resolves to an earlier provider, the lookup can return OpenIPC again and the UI stops responding.

The preload library uses `-Wl,-Bsymbolic-functions` so internal references to functions defined here stay local. The handlers remain exported and each provider can forward to the next. [The package check](../test/package.py) verifies both the exports and the absence of dynamic relocations for the four shared handlers.

### Switching video sources

[picker.c](../preload/picker.c) coordinates switches at the Select Aircraft radio group. Another provider can handle a press before the stock setter or skip the stock confirmation entirely. The mod therefore wraps the setter of the newly created group, keeping its data source, model, getter and original setter. It identifies its own tile from the current enumeration. No other mod's name, row number, service files or private commands are required.

- **Leaving OpenIPC.** Normal DJI choices keep their stock confirmation and cancellation. For an extension row or a direct stock switch, hold the choice until both recorders are idle, recorder settings are restored, the viewer and radio leases are free, VIDEO0 is unoccupied and the stock receiver is running. Remove the status row, connection hint and liveview bindings before forwarding the original press. A stale group, a changed product or a failed return cancels the handoff.
- **Entering OpenIPC.** Check the receiver configuration, pairing file and aircraft state first. If the group reports another extension as active, reselect the existing DJI row through that group's setter. This lets the previous provider use its own exit path. A temporary worker checks the radio lease, stock service and display owners off the UI thread. The UI checks the previous selection and aircraft at each sample. All checks must agree for 500 ms, with no gap over 250 ms. A 12 s timeout leaves the new receiver stopped. Entering from DJI and watching a live stream skip this check.
- **Compatibility.** A source must participate in the stock picker, report its active selection and release its resources when the original aircraft is selected. [Host tests](../test/picker.c) exercise providers on either side of the OpenIPC row. An independent receiver outside this picker has no automatic handoff.

## Follow a selection

1. [openipc.c](../preload/openipc.c) extends the stock aircraft list through Tinkerglass symbol interposition. It delegates stock items to the next provider. [tile.c](../preload/tile.c) creates the additional item using a 200 × 120 RGBA bitmap. The mod checks the menu ABI before enabling the entry.
2. [launch.c](../preload/launch.c) handles confirmation, prepares a session and requests the viewer through the core menu. The UI process never runs the DSP loader or decoder. [session.h](../include/session.h) ties each launch to the menu PID, channel and a monotonic selection token. A stale viewer cannot claim the next session.
3. [viewer.c](../viewer/viewer.c) starts the receiver supervisor and WFB receiver in children. The video path opens only after the first validated picture. [service.c](../radio/service.c) checks the N3 model, build, UI health, unused video plane, session, pairing file and image fingerprints. It holds the receiver lock across the worker's lifetime and return to DJI.
4. [tg_view.c](../viewer/tg_view.c) reports **advancing VIDEO0 counters**. [video_model.c](../preload/video_model.c) applies liveview state on the stock UI thread. [connection_ui.c](../preload/connection_ui.c) binds the selection, connection text and Status item. The quality indicator comes from WFB fragment counters. The bitrate comes from submitted HEVC bytes. Neither measurement indicates flight readiness.
5. A signal outage ages out video readiness while leaving the selection in place. [rx_settings.c](../preload/rx_settings.c) reads the receiver settings from Tinkerglass. The stock Transmission page has no OpenIPC controls. [return.c](../preload/return.c) coordinates the next choice with receiver shutdown and restoration of the stock receiver path.

### Changing the receiver during live video

Tinkerglass saves each live setting as the user steps through its values. [tune_guard.h](../preload/tune_guard.h) compares the effective channel and width with the running receiver. After the first picture, including signal gaps, [launch.c](../preload/launch.c) keeps that receiver running while the settings popup owns the buttons. The observer checks the SDK popup lock without blocking and reads the final selection again on close. The console status card reports the running input independently of the edited fields.

The Tinkerglass console can start from the FPV shortcut with the DJI menu hidden, so [openipc.c](../preload/openipc.c) attaches the confirmation to the root view. The [settings writer](../preload/tune_writer.h) restores the active settings if the saved draft still matches, leaving independent preferences such as Record OSD alone. It serializes saves away from the observer so a config lock or flash sync cannot block recording checks. A positive answer for the same receiver session commits the new input. Navigating the console, cancelling or returning to the original settings never requires a receiver restart.

## Follow a frame

```text
N3 ANT0–ANT3 (HT20)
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
| [Decoder](../viewer/hevc.c) | [n3_live_au.c](../viewer/n3_live_au.c) bounds the input queue and trims to a verified random-access picture under pressure. The stock OMX splitter routes decoded NV12 to the display and the clean media channel. The codec's optional debug callbacks discard dump requests. |

### Pacing the decoder

The [frame clock](../viewer/frame_clock.h) schedules complete pictures on the consumer side of the queue. The receiver and HEVC reader can still deliver a burst while the decoder waits. The clock preserves submission order and leaves the queue's existing overload policy in place.

On the N3's 60 Hz panel the [display monitor](../viewer/tg_view.c) periodically brackets one VOP0 configuration interrupt. While video is active it makes up to 21 short reads every six seconds, retrying a failed attempt after 1.5 seconds. It ignores busy locks, [unrecognized counters and wide timing intervals](../include/display_edge.h). Only the monotonic timestamp crosses to the decoder thread. The monitor clears it when video progress stops.

The clock estimates the first refresh available to the previous picture using a 3.45 ms allowance for decoding and display queueing. It aims to submit the next picture 200 µs after that refresh. Two more queued pictures or 36 consecutive frames with over 8 ms to spare allow an earlier submission.

Large frames can interrupt that streak even when most pictures wait nearly a full refresh. A second counter adds one for a predicted wait over 13 ms, or two if another picture is ready. A shorter wait subtracts two down to zero. A missed target, a clock reset or an advance clears the counter. At 40 the clock advances the current picture, subject to the same 11 ms minimum submission interval. This rule can only shorten a scheduled wait. A backlog of three or more retains immediate catch-up. The scheduler submits pictures in order without waiting for a keyframe. Two adjacent pictures may reach the same display refresh.

At startup, after a gap over 50 ms or without a valid observation in the last 15 seconds, the viewer uses its original 60 Hz clock. One or two additional pictures shorten the wait by up to 30 or 500 µs respectively. A VIDEO0 drop with a buffered picture permits one 2 ms adjustment with a 60-frame cooldown. The monitoring path runs in both builds. Per-frame timing reports remain exclusive to Debug.

### Why the two widths differ

For **HT20**, the radio and M7 agree on mask `0x0f`. One 64-bit record holds four simultaneous pairs of signed I/Q bytes. The [four-path estimator](../radio/dsp/quad.py) uses each path’s energy and all six cross-correlations to choose complex weights. It keeps them fixed across a packet, including training that straddles a sample block. After a discontinuity the next block can establish new weights.

During the input transpose, CEVA rotates and adds ANT0 and ANT1 to form P, and ANT2 and ANT3 to form Q. The sum P + Q drives packet detection. Both the sum and difference P − Q feed the two existing FFT paths and joint payload demapper. This groups four observations into two before the FFT. It preserves the 24 KiB DMA block, the two A55 decoding workers and the original packet schedule. Four independent per-subcarrier channel estimates would require a different design.

For **HT40**, mask `0x0c` selects two adjacent half-channels with signed 16-bit I/Q. CEVA preserves both projections for the [wide-channel decoder](../radio/ht40.c) and the A55 uses three workers. The build verifies the image and transfer layout. Measuring receiver performance requires hardware.

### Reading the DSP sources

The Python files in [radio/dsp](../radio/dsp) run **at build time**. They emit CEVA instructions through the pinned OpenOFDM assembler. Python never runs on the goggles.

- `assemble.py` fixes the image layout and checks bootstrap execution. `layout.py` defines working memory, constant tables and shared state. These addresses also appear in the [M7 contract](../radio/ceva.h).
- `resident.py` schedules bounded work. `direct.py` samples the hardware cursor. `ingest.py` and `rate.py` read and resample the input.
- `scan.py` and `window.py` find preambles and join blocks. `header.py` identifies frame parameters before payload processing.
- `phy.py` schedules the payload work. `carrier.py` corrects frequency and phase, `mrc.py` combines branches, and `demap.py` produces soft decisions. `handoff.py` exports them to the A55. `ht40.py` handles split-channel input.
- `selftest.py` checks locally generated signals at startup. The DSP's LDPC and checksum code remains necessary for this check even though live frames finish on the A55.

## Recovery while watching

Both widths use a single USB payload buffer. On HT20 the DSP stages a fixed 10,240-byte block of packed soft decisions by DMA. The M7 checks the result type, length and symbol count. It sends the 64-byte header and only the valid prefix, adding 64 zero bytes when required to end on a short USB packet. Progress and final reports use the header alone. HT20 uses ABI 5 so a host expecting the previous fixed transfer size cannot start a mismatched stream. HT40 retains ABI 4.

The DSP publishes a result only after DMA completes. The M7 acknowledges it after USB releases the shared buffer. The DSP keeps both the published result and any completed internal result intact while it waits. It can continue acquiring samples and use two existing snapshot slots. A long delay can still cost packets once those slots fill.

The original 4,096-loop threshold now increments `ack_long`. A separate limit of 16,640,000 M7 cycle-counter ticks bounds a live but delayed acknowledgement. The firmware checks elapsed ticks across counter wrap, checks a stalled heartbeat independently and reports an impossible forward sequence as `BAD_ACK`. The host never retries that error in place.

After a validated final report for `NO_ACK` or a stalled sample ring, [service.c](../radio/service.c) can restart the DSP once per minute without closing the WFB pipe or video session. It first drains the decoder workers and releases the USB transfers. The selected viewer and receiver session must still match. Cancellation, malformed transfers, USB failure and unsuccessful recovery retain the full supervisor path.

In a [Debug build](../CONTRIBUTING.md#build-modes), `radio.report` records peak ACK and USB waits in ticks and whether this reception used the recovery path. `recovery.report` measures time from the restart and from the previous final report to the first transfer. Kind 1 is a receiver packet and kind 2 is a progress message. Neither timing measures when a new frame reached the screen. Release retains the same recovery decisions and watchdog deadlines with the profiling and report writers compiled out.

## Hardware and storage boundaries

The [OpenOFDM patch](../radio/openofdm.patch) applies only to build-directory copies. It adds the stream command, 30.72 MS/s sampling, split-channel tuning and selection of the compressed DSP image. The upstream loader temporarily suspends the stock SDR service, reinitializes the receiver path and loads the OpenOFDM image in RAM. The mod leaves the menu process and pairing settings unchanged and does not write directly to system partitions.

The supervisor allows 45 seconds for startup, then requires worker progress within 4.5 seconds. Progress is independent of receiving a usable video packet. On timeout or cancellation it terminates its own child, allows 1.8 seconds for shutdown, and asks OpenOFDM to restore the stock receiver path if needed. These limits bound a failed worker. They do not impose a viewing duration or guarantee hardware recovery.

| Location managed by Tinkerglass | Contents |
| --- | --- |
| Mod configuration | `openipc.conf` with channel group, primary channel, width and Record OSD. An older `rx.channel` setting can be migrated. |
| Mod data directory | The SDK uploads `gs.import`. [key_import.h](../preload/key_import.h) validates the pairing file before installing `gs.key`. The directory mode is 0700 and the final file mode is 0600. |
| Mod run directory | `viewer.state` and `rf.lock`. Debug builds also write bounded session, receiver, recovery, WFB, video and timing summaries. Each summary keeps one preceding copy. No receiver sample snapshots, pairing files or video are logged by these summaries. |

## Native recording and playback

The N3 live viewer schedules 60 pictures per second. While both stock recorders are idle, [recorder.c](../preload/recorder.c) saves their current rates, requests `60000/1000` from the shared encoder and reads back both IDs. It sets ID 1 separately only if it did not follow ID 0. This keeps manual and Find My Drone playback aligned with 60 fps input even when DJI previously used 50 fps. On exit, the observer restores the saved fractions once both recorders are idle and leaves newer DJI rate selections alone. [record_rate.h](../preload/record_rate.h) describes the frame-rate field for firmware 01.00.0900.

[omx_graph.c](../viewer/omx_graph.c) follows the two outputs in the N3 liveview configuration. The VC8000D and the input of the native splitter use the same 2048-byte stride for 1920×1080 NV12. Port 1 feeds the renderer. Port 2 runs through DJI's lazy 2D copy to the local media channel used by the recorder. The UI is composed downstream on a separate plane. No video frames pass through the menu process. If the extra graph cannot start, the viewer releases its components and tries the direct display graph once. Display-only sessions cannot replace a Find My Drone clip.

On N3 01.00.0900, `dji_media_server` owns the media data channel (MDC) service. The OMX sender tries to start a provider in its own process. [codec_callbacks.c](../viewer/codec_callbacks.c) supplies a local resource handle for this request in the standalone viewer only. The sender still connects to DJI's service. This keeps recorder callbacks working after the viewer exits. A successful stop request alone cannot prove that the native recorder has returned its buffers.

The two DJI recorders share one encoder and one input. The Tinkerglass `record_osd` switch selects the composited panel (default) or the clean camera feed. The latter requires the viewer's media channel. [recorder.c](../preload/recorder.c) waits for advancing VIDEO0 frames, changes the running service only when both IDs are idle and verifies the selected input before recording. A pending tap or a background start also holds the current input. The observer restores the original source on exit without writing the saved DJI preference. A manual Quick Bar request (ID 0) also requires a writable microSD target. The DJI media service writes the file and publishes it to the album.

[find.c](../preload/find.c) starts DJI's separate Find My Drone recorder (ID 1) after two seconds of confirmed video. **This can replace the previous rescue clip.** The observer qualifies only the same viewer and recorder instance. The return site of the periodic source check in `bgRecTask` is build-specific. It is `+0x4bc` on 29024 and `+0x4dc` on 41539. Only the matching site can retain a live recording that OpenIPC started. Explicit stops, recordings started by DJI and flight state remain under DJI's control.

Both modes use the viewer's VIDEO0 timestamps. A menu redraw cannot extend reception or stop a clip. A 400 ms gap or a source change resets the two-second start window. An active background recorder follows the viewer's 750 ms signal-loss boundary. On confirmed loss the observer closes the clip through DJI. A brief reconnection has to pass the full start check again. The stock Safety menu decides when the clip is available. DJI determines the rolling duration, file location and playback path.

Changing the channel, returning to DJI or opening the local player drains the recorders before releasing VIDEO0. [playback.c](../preload/playback.c) defers the original player Start until the display is free. The mod never opens a clip or maintains a second cache.
