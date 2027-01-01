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
- `bash test/plan.sh` uses the real SDK planner and a memory-only N3 filesystem after building. It verifies adding, reading back, keeping and removing the release. For an upgrade preview, use `bash test/plan.sh /path/to/previous.zip`.
- `python3 test/package.py dist/tinkerglass-mod-zv300.zip` compares the package with the current local build. It expects the corresponding files under `build/radio/`. Use the release checksum for downloads from another build host.

Keep test data synthetic. Never commit pairing files, device reports, recordings, runtime logs, host application bundles or generated firmware. Describe the tested firmware and distinguish a planner preview from physical hardware results.

## Verify a release

From the directory containing both downloaded files, replace the tag below with the version you are checking.

```sh
shasum -a 256 -c SHA256SUMS
gh attestation verify tinkerglass-mod-zv300.zip \
  --repo xixiha5230/tinkerglass-mod-openipc \
  --source-ref refs/tags/v0.4.22 \
  --signer-workflow xixiha5230/tinkerglass-mod-openipc/.github/workflows/build.yml
```

The attestation binds the ZIP to its GitHub Actions build. Marketplace review and physical bench testing are separate checks.

## Publish a version

1. Update `version` in [mod.json](mod.json), document the supported scope and push the reviewed commit. Wait for the main branch build to pass.
2. Tag that commit `vX.Y.Z` to match the manifest. The [workflow](.github/workflows/build.yml) builds with read-only repository access. A separate tag-only job downloads the archive, verifies its checksum, attests it and publishes the release. The release job never checks out the repository or executes the Mod.
3. Download and verify the release. Run `node build/deps/tinkerglass/bin/tg.js mod review <release-url>`. This project needs a custom workflow to compile the static libraries and radio images before SDK packaging. Include the build steps and generated assets in review notes.
4. Open a [Mod review issue](https://github.com/tinkerglass-org/tinkerglass-mods/issues/new?template=mod-review.yml) for that exact release. List the firmware actually tested, affected UI functions, files, receiver transition and outstanding risks. Publish changes under a new version and submit it separately.
