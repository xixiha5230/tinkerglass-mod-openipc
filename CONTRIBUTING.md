# Building and maintaining the Mod

[Architecture and device boundaries](docs/architecture.md) · [Tinkerglass Mod SDK](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md) · [Review process](https://github.com/tinkerglass-org/tinkerglass-mods)

## Build from a clean checkout

Use macOS on Apple silicon or Linux on x86-64. Install a host C/C++ compiler, Git, Make, Bash, curl, tar with XZ support, shasum and the zlib development headers. Use Node.js 24, pnpm 12.23.0, Python 3.13 and the Android NDK r28c. The build uses the NDK's Android 28 arm64 compiler.

```sh
git clone https://github.com/xixiha5230/tinkerglass-mod-openipc.git
cd tinkerglass-mod-openipc
python3 -m venv .venv
. .venv/bin/activate
python3 -m pip install --only-binary=:all: -r requirements.txt
export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/28.2.13676358"
bash build.sh
bash test/plan.sh
```

Set `ANDROID_NDK_HOME` to your actual NDK directory if the SDK is installed elsewhere. If Arm GNU Toolchain 14.2.Rel1 for `arm-none-eabi` is absent from `PATH`, [toolchain.sh](scripts/toolchain.sh) downloads and checks the official archive under `build/`. The first build needs network access. It neither connects to goggles nor changes device state.

The outputs are `dist/tinkerglass-mod-zv300.zip` and `dist/SHA256SUMS`. Generated files stay under `build/` and `dist/`. Both directories are disposable. Leave them out of commits.

### Build modes

| Command | Output directory | Diagnostics |
| --- | --- | --- |
| `bash build.sh` or `bash build.sh --release` | `dist/` | Failure warnings only. No profiling clocks, histograms, or session report writes. |
| `bash build.sh --debug` | `dist/debug/` | Adds a debug version suffix, informational logs and timing summaries for bench tests. |
| `bash build.sh --bench` | `dist/bench/` | Adds local mode control with release logging. |
| `bash build.sh --bench-debug` | `dist/bench-debug/` | Includes both local mode control and debug measurements. |

All builds use the same compiler optimizations, radio images, frame scheduler and recorder settings. Local variants use a temporary source tree with a private copy of [build_mode.h](include/build_mode.h). The SDK, native archives and host fixtures all compile with that header. Release keeps the counters used for the live OSD, timeouts and recovery. There is no runtime logging switch.

Keep per-packet and per-frame probes inside `#if OPENIPC_DEBUG`. Use `OPENIPC_INFO` for occasional menu diagnostics and keep side effects out of its arguments. The release build discards those arguments. The package test checks the manifest and both ELF files. Run `python3 test/package.py dist/debug/tinkerglass-mod-zv300.zip --debug` to verify a debug build explicitly.

### Switch a stationary N3 from the host

Use a `--bench` or `--bench-debug` package on a cooled stationary setup with the aircraft off and ADB already authorized. Back up any Find My Drone clip first. Reception can replace it after two seconds. Set `ANDROID_SERIAL` to the target N3 or pass `--serial` for each command.

```sh
python3 scripts/mode.py status
python3 scripts/mode.py openipc
python3 scripts/mode.py dji
```

The [host tool](scripts/mode.py) publishes a one-time request under the mod’s private run directory. The [bench handler](preload/bench_mode.h) posts it to the goggles’ UI queue. Requests use the same receiver and return functions as the aircraft menu. Repeating the current selection leaves it running. `waiting` means OpenIPC is selected and awaiting video. `live` means the viewer is playing. A DJI return waits for viewer shutdown and stock radio service restoration. On timeout, check status. The tool never retries a switch, sends keys or selects a different DJI aircraft.

Only publish the standard release package. Release and plain debug builds omit the control endpoint.

### What gets built

| Input | Build step |
| --- | --- |
| [Pinned dependencies](scripts/deps.sh) | Fetch exact Git commits for Tinkerglass, OpenOFDM, wfb-ng, OpenN3Display's OMX loader and libpcap headers. Verify the FFmpeg and libsodium archives by SHA-256. |
| [Radio images](radio/firmware.py) | Generate the N3 contracts, patch copies of OpenOFDM sources, compile three controller images and assemble the DSP bootstrap and both profiles. Verify the reset vectors, image sizes and **uncompressed** hashes. Generate the runtime hash table from the finished assets. |
| [Media libraries](scripts/media.sh) | Cross-compile FFmpeg's in-memory SDP/HEVC path and libsodium as static libraries. |
| [Native libraries](scripts/native.sh) | Compile the radio client, A55 decoder, wfb-ng receiver and WFB adapter. These archives are linked into the single viewer executable. |
| [Mod package](build.sh) | Run the SDK's strict source check, `tg dev pack` and strict release check. Verify the exact file set, sizes, modes, hashes and manifest against the checkout. |

The SDK checkout is pinned to [225afd6](https://github.com/tinkerglass-org/tinkerglass/tree/225afd69600212cc01c75268bb93a778d896824b). Keep the SDK and third-party checkouts clean. When changing a pin, review its diff and rebuild with an empty `build/` directory. If a radio digest changes, inspect the source and generated instructions before reviewing a corresponding change to `DIGESTS`. A digest mismatch is a build failure.

## Run focused checks

- `bash test/run.sh` runs the host tests without a device. These cover menu state, storage gates, session state, channel geometry, video queue pressure, loss and recovery. The OpenMAX lifecycle test uses the headers fetched by `bash scripts/deps.sh`. It checks the clean and display-only graphs against an in-memory IL implementation. Install `pkg-config` and the FFmpeg 7 or newer development libraries to include the in-memory RTP test. A missing host FFmpeg is reported as a skip.
- `bash test/plan.sh` exercises the pinned SDK's flat layout for 01.00.0900 and versioned layout for 01.00.1500 in memory. It verifies adding, reading back, keeping and removing the same ZIP. Use `bash test/plan.sh /path/to/previous.zip` to preview an upgrade on 01.00.0900.
- `python3 test/package.py dist/tinkerglass-mod-zv300.zip` compares the package with the current local build. It expects the corresponding files under `build/radio/`. Use the release checksum for downloads from another build host.

Keep test data synthetic. Never commit pairing files, device reports, recordings, runtime logs, host application bundles or generated firmware. Describe the tested firmware and distinguish a planner preview from physical hardware results.

## Measure a stationary N3 session

Use a cooled bench setup with the aircraft off. Back up any Find My Drone clip you need. The stock recorder can replace it after two seconds of reception. Start OpenIPC normally and select an N3 that already has an authorized ADB connection. The host sampler reads display counters in both modes. Install a debug build for additional session summaries. The sampler never sends keys, retunes the receiver or copies video.

```sh
mkdir -p build/bench
python3 scripts/bench.py capture --serial "$ANDROID_SERIAL" --interval 2 --seconds 1920 build/bench/run.ndjson
python3 scripts/bench.py summary --max-step 3 build/bench/run.ndjson
```

Set `ANDROID_SERIAL` to the N3 serial shown by `adb devices -l`. Each capture requires a new output file. The command pins the selected transport for the entire run. On N3, the sampler takes the viewer's display diagnostic lock before reading the driver. Avoid running a second reader of `/proc/display` at the same time.

To check for interference from display diagnostics, run a separate control with `--state-only --interval 5`. This reads the viewer state and media service status only. Its summary reports observed session counts and availability. It cannot verify frame progress or catch every interruption between polls.

For a 30-minute run, leave the selection untouched for the first 1,800 seconds. Then exit OpenIPC normally while capture is still running to collect final counters. Use a separate run with `--interval 0.5` and `--max-step 1` for loss and playback tests. Record the transmitter power events separately. Never infer transmitter boot time or glass-to-glass latency from these samples.

- `windows` contains continuous live VIDEO0 observations for one menu, viewer, request and channel. Frame progress is a driver counter. Drop and repeat are independent counter deltas. A stalled interval means two adjacent samples had equal frame counts.
- `breaks` marks gaps between measured windows. `not_ready_samples` counts explicit waiting states of the preceding viewer. `between_live_s` measures the separation of the live samples on either side. A menu handoff, an invalid read or a counter reset can also split a window.
- `other_display` describes a different VIDEO0 owner after the viewer is disabled. Confirm the player in the UI. Intentional pauses count toward internal holds. A final frame held at the end is excluded.
- `reports` includes changed Debug summaries for identified viewers. These can cover time before the first sample. The initial summaries, unrelated workers and ambiguous PID reuse are excluded. A recorder's displayed duration alone cannot establish the age of every frame.

Debug accumulates fixed-size histograms in memory. A normal exit writes aggregate results, including startup. Durations are in microseconds. Percentiles use the upper end of a 250 µs bucket, capped at the observed maximum. Ranks at or above 64 ms use the maximum. Avoid adding percentiles across stages.

| Debug field prefix | Interval |
| --- | --- |
| `radio.age` | A55 job enqueue to ordered retirement, including time waiting for earlier jobs |
| `wfb.assembly` | First accepted RTP fragment to a complete picture after WFB processing |
| `timing.queue` | Picture enqueue to the start of the decoder consumer callback |
| `timing.pacing` | Planned wait until the next submission deadline |
| `timing.submit` | Picture enqueue through the decoder submission call, including queue and pacing |

`timing.gaps_gt25ms` counts intervals over 25 ms between successful submissions. Measuring the camera, display scanout or optical latency requires separate observations.

## Verify a release

From the directory containing both downloaded files, replace the tag below with the version you are checking.

```sh
shasum -a 256 -c SHA256SUMS
gh attestation verify tinkerglass-mod-zv300.zip \
  --repo xixiha5230/tinkerglass-mod-openipc \
  --source-ref refs/tags/v0.4.25 \
  --signer-workflow xixiha5230/tinkerglass-mod-openipc/.github/workflows/build.yml
```

The attestation binds the ZIP to its GitHub Actions build. Marketplace review and physical bench testing are separate checks.

## Publish a version

1. Update `version` in [mod.json](mod.json), document the supported scope and push the reviewed commit. Wait for the main branch build to pass.
2. Tag that commit `vX.Y.Z` to match the manifest. The [workflow](.github/workflows/build.yml) builds with read-only repository access. A separate tag-only job downloads the archive, verifies its checksum, attests it and publishes the release. The release job never checks out the repository or executes the Mod.
3. Check the `marketplace` job. After publication it announces the exact tag to the [Tinkerglass Mod Proxy](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mod-proxy.md) and checks that the listed OpenIPC version and ZIP SHA-256 match the release. If the proxy is temporarily unavailable, rerun just this job. Keep the existing tag and release.
4. Download and verify the release. Run `node build/deps/tinkerglass/bin/tg.js mod review <release-url>`. This project needs a custom workflow to compile the static libraries and radio images before SDK packaging. Include the build steps and generated assets in review notes.
5. Open a [Mod review issue](https://github.com/tinkerglass-org/tinkerglass-mods/issues/new?template=mod-review.yml) for that exact release. List the firmware actually tested, affected UI functions, files, receiver transition and outstanding risks. Publish changes under a new version and submit it separately.
