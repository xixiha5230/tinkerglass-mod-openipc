<p align="center">
  <img src="docs/images/openipc-n3.svg" width="100%" alt="A Tinkerglass mod connecting an OpenIPC camera directly to the N3 over the air">
</p>

<h1 align="center">Watch OpenIPC live on DJI Goggles N3</h1>

<div align="center">

Select OpenIPC in the stock aircraft list. The N3 receives WFB-ng through its own antennas and decodes 1080p HEVC in hardware. You can watch without an external Wi-Fi adapter or a computer.

**[简体中文](README.zh-CN.md)** · **[Download v0.4.20](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/tag/v0.4.20)** · [Setup](#first-picture) · [Tuning](#receiver-settings)

</div>

> [!WARNING]
> **Alpha for stationary bench testing only. Do not fly.** OpenIPC temporarily takes over the DJI radio. Disconnect aircraft, keep the equipment powered and cooled, and stop other radio mods. Returning to DJI may require a power cycle.

## Inside the goggles

<table>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/select-aircraft.png" width="100%" alt="OpenIPC highlighted below DJI O4 Air Unit Pro in the N3 aircraft list">
      <br><strong>1 · Select OpenIPC</strong><br>
      In <b>Status → Switch Aircraft</b>, select OpenIPC and confirm. Browsing the list leaves DJI active.
    </td>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/change-channel.png" width="100%" alt="The channel picker open while the goggles wait for OpenIPC on CH157">
      <br><strong>2 · Tune the receiver</strong><br>
      Change channel and width in <b>Transmission → Pilot</b>, even while waiting for video.
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/live-status.png" width="100%" alt="OpenIPC Status shows a green check and CH161, 5805 MHz, HT20 over the live bench feed">
      <br><strong>3 · Check live video</strong><br>
      A green check in <b>Status</b> confirms live video. If the signal drops, OpenIPC stays selected.
    </td>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/quick-settings.png" width="100%" alt="The stock screen brightness slider over live OpenIPC video">
      <br><strong>4 · DJI shortcuts</strong><br>
      Push the <a href="https://dl.djicdn.com/downloads/DJI_Goggles_N3/DJI_Goggles_N3_User_Manual_en.pdf#page=15">5D button</a> backward to adjust brightness or turn on defogging over the live feed.
    </td>
  </tr>
</table>

*N3 bench captures from 0.2.0 (1), 0.4.11 (2) and 0.4.14 (3–4). The red text comes from the camera’s serial overlay. The current menu has separate frequency and width controls.*

## First picture

- **Goggles** — DJI Goggles N3 (`zv300`), firmware **`01.00.0900`**, build `29024`. This is the only target for this release.
- **Client** — use a [Tinkerglass](https://github.com/tinkerglass-org/tinkerglass) build that lists **Goggles N3**. A client that lists only Goggles 3 cannot install this mod.
- **Camera** — an OpenIPC transmitter using the [profile below](#receiver-settings) and its matching **64-byte ground-station key** (`gs.key`). The ZIP contains no keys.

### Install and pair

1. **Get the mod.** Download [tinkerglass-mod-zv300.zip](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/download/v0.4.20/tinkerglass-mod-zv300.zip) and [SHA256SUMS](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/download/v0.4.20/SHA256SUMS). [Verify the checksum and build provenance](CONTRIBUTING.md#verify-a-release). Leave the ZIP intact.

2. **Install in Tinkerglass.** Connect the N3 over USB. Open **Mods → Add or remove mods → Add Mod from ZIP file**. If the ZIP option is hidden, enable **More → Developer mode → Show and install untrusted mods** for this session. Select the ZIP, choose **Review**, keep any other mods you want, then **Install**. Wait for **Mods are running**.

3. **Pair once.** With the receiver idle, open **Mods → OpenIPC** and import `gs.key` under **接收密钥**. Skip this if already paired to the same transmitter. **Saved** confirms the upload. A live picture confirms the match.

4. **Start receiving.** Press the 5D button and confirm **Status → Switch Aircraft → OpenIPC**. A fresh install listens on **CH161 (5805 MHz), 20 MHz**. Match your transmitter under **Transmission → Pilot**. Confirming a change retunes the receiver in place. Video starts after an authenticated WFB session and a complete keyframe.

**To return to DJI**, confirm your original DJI model in **Status → Switch Aircraft**. The mod leaves DJI pairing settings intact.

<details>
<summary><strong>Updating, starting at power-on or removing the mod</strong></summary>

- **Update** by adding the new ZIP with OpenIPC still selected. Check the version and any proposed removals in **Review** before installing.
- **Startup** is managed by Tinkerglass. If the client shows **Mods are stopped**, use **Start mods**. OpenIPC leaves **Start at power-on** unchanged.
- **Remove** just OpenIPC by deselecting it in **Add or remove mods** and reviewing the changes. The **More → Uninstall** action applies to the entire framework.

</details>

## Receiver settings

The controls adjust the goggles only. Start with **20 MHz** so both antenna paths receive the same channel. In this release, look for **OpenIPC 频率** (frequency) and **OpenIPC 带宽** (width) in **Transmission → Pilot**.

| Match on both ends | Bench profile |
| --- | --- |
| Primary channel | CH100–144 (5500–5720 MHz) or CH149–177 (5745–5885 MHz), in steps of four |
| Width | **20 MHz** with ANT2 + ANT3 diversity by default. **40 MHz** is experimental |
| Radio | MCS1, long guard interval, STBC 1, LDPC 1 |
| WFB-ng | Link ID `7669206`, radio port `0`, matching `gs.key` |
| Video | H.265 / HEVC Main, 8-bit, 1920 × 1080 at 60 fps, RTP payload type `97` |

**Which channel do I choose for HT40−?** If your transmitter reports `CH161 HT40-`, select **CH161 (5805 MHz)** and **40 MHz**. The N3 adds CH157 automatically. The pair is centered on 5795 MHz, while the menu shows the primary channel.

## Questions from the bench

<details>
<summary><strong>It says “Connecting” or the picture disappeared. What should I check?</strong></summary>

Leave OpenIPC selected. Confirm the transmitter is sending, then check the primary channel and width in **Transmission → Pilot**. Check the WFB link ID, radio port and HEVC profile against the table. If you changed transmitters, import the matching ground key while the receiver is idle. After a signal interruption the receiver waits for a decodable picture.

</details>
<details>
<summary><strong>What do the video indicators measure?</strong></summary>

The bitrate comes from HEVC data sent to the decoder. The quality bars reflect missing WFB fragments. They do not measure RSSI or a flight-control link. OpenIPC supplies no aircraft telemetry or camera controls.

</details>
<details>
<summary><strong>Can I record video or use Find My Drone?</strong></summary>

The stock manual recording control requires live video and a writable microSD card. Recording to the card and playing clips in the DJI album still need device testing. **Find My Drone does not receive new OpenIPC clips.**

</details>

## What has been tested

Earlier N3 builds received live video on the internal radio while the stock interface stayed active. On 0.4.14, video continued while brightness was changed and restored. On 0.4.18, matching both ends at 20 → 40 → 20 MHz brought the picture back after each change. Those short runs showed dropped frames.

The standalone **v0.4.20** has passed automated build, stream and installation-plan checks. **It still needs verification on physical goggles**, including cold startup, recovery and return to DJI. Follow the [Tinkerglass review](https://github.com/tinkerglass-org/tinkerglass-mods/issues/82).

**[Report a bench result](https://github.com/xixiha5230/tinkerglass-mod-openipc/issues/new)** with your firmware, mod version, transmitter profile, steps and what appeared in Status. Keep keys, recordings and full device reports private.

## Under the hood

The CEVA DSP reads samples directly from the N3 radio. The M7 streams results over internal USB to the A55 for error correction. [wfb-ng](https://github.com/svpcom/wfb-ng) and [FFmpeg](https://ffmpeg.org/) recover the video stream, then the N3 hardware decoder feeds the stock video layer beneath the menus.

The [mod manifest](mod.json) uses schema 3 and targets [Tinkerglass SDK 1.10.0](https://github.com/tinkerglass-org/tinkerglass/tree/225afd69600212cc01c75268bb93a778d896824b) with `core.menu` and `core.display` 1.x.

[Follow a frame](docs/architecture.md#follow-a-frame) · [Build and contribute](CONTRIBUTING.md) · [Build checks](https://github.com/xixiha5230/tinkerglass-mod-openipc/actions/workflows/build.yml)

Built on [Tinkerglass](https://github.com/tinkerglass-org/tinkerglass), [OpenOFDM](https://github.com/OpenOFDM/openofdm) and [OpenN3Display](https://github.com/nitinbngowda/OpenN3Display). Maintained by [@xixiha5230](https://github.com/xixiha5230) · [AGPL-3.0-or-later](LICENSE) · [Credits and notices](NOTICE). Independent project, unaffiliated with DJI.
