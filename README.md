<p align="center">
  <img src="docs/images/openipc-n3.svg" width="100%" alt="A Tinkerglass mod connecting an OpenIPC camera directly to the N3 over the air">
</p>

<h1 align="center">Watch OpenIPC live on DJI Goggles N3</h1>

<div align="center">

Select OpenIPC in the stock aircraft list. The N3 receives WFB-ng through its own antennas and decodes 1080p HEVC in hardware. You can watch without an external Wi-Fi adapter or a computer.

**[简体中文](README.zh-CN.md)** · **[Download v0.4.29](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/tag/v0.4.29)** · [Setup](#first-picture) · [Tuning](#receiver-settings)

</div>

> [!WARNING]
> **Alpha for stationary bench testing only. Do not fly.** OpenIPC temporarily uses the N3 internal receiver path for the bench session. Power off the aircraft, keep the equipment powered and cooled, and close other wireless modules. Returning to DJI may require a power cycle.
>
> **Save any Find My Drone clip you need before testing.** After two seconds of stable OpenIPC video, the stock background recorder can replace the previous clip, even without a microSD card or a manual recording.

## Inside the goggles

Set up the receiver in **Tinkerglass → Mods → OpenIPC**. Choose the video source in **Status → Switch**. Both screens below are from an N3.

<table>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/openipc-settings.png" width="100%" alt="OpenIPC settings in Tinkerglass showing CH161, 20 MHz and Record OSD on">
      <br><strong>1 · Match the transmitter</strong><br>
      Set the band, primary channel and width. Use <b>Record OSD</b> to include the goggles menus and OSD in recordings.
    </td>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/select-aircraft.jpg" width="100%" alt="Stock aircraft picker with a green check beside OpenIPC below DJI O4 Air Unit Pro">
      <br><strong>2 · Select OpenIPC</strong><br>
      Open <b>Status</b>, choose <b>Switch</b> at the top right and confirm OpenIPC in the aircraft list.
    </td>
  </tr>
</table>

The green check next to the receiving status confirms the goggles are displaying video. A signal interruption keeps the selected source.

<sub>The settings view is from v0.4.28. The stock picker is from v0.4.19 and uses an AI-generated landscape behind the UI.</sub>

<details>
<summary><strong>How do I adjust brightness or turn on defogging during live video?</strong></summary>

Push the [5D button](https://dl.djicdn.com/downloads/DJI_Goggles_N3/DJI_Goggles_N3_User_Manual_en.pdf#page=15) backward to open the stock shortcut menu. Move left or right to select brightness or defogging and press to confirm.

![Stock shortcut menu with brightness selected next to the defogging and recording controls](docs/images/shortcuts.jpg)

</details>

## First picture

- **Goggles** — DJI Goggles N3 (`zv300`). The v0.4.29 ZIP supports **`01.00.0900`** (build `29024`) and **`01.00.1500`** (build `41539`).
- **Client** — use a [Tinkerglass](https://github.com/tinkerglass-org/tinkerglass) build that lists **Goggles N3**. A client that lists only Goggles 3 cannot install this mod.
- **Camera** — an OpenIPC transmitter using the [profile below](#receiver-settings) and its matching **64-byte pairing file** (`gs.key`). The ZIP contains no pairing files.

### Install and pair

1. **Get the mod.** Download [tinkerglass-mod-zv300.zip](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/download/v0.4.29/tinkerglass-mod-zv300.zip) and [SHA256SUMS](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/download/v0.4.29/SHA256SUMS). [Verify the checksum and build provenance](CONTRIBUTING.md#verify-a-release). Leave the ZIP intact.

2. **Install in Tinkerglass.** Connect the N3 over USB. Open **Mods → Add or remove mods → Add Mod from ZIP file**. If the ZIP option is hidden, enable **More → Developer mode → Show and install untrusted mods** for this session. Select the ZIP, choose **Review**, keep any other mods you want, then **Install**. Wait for **Mods are running**.

3. **Pair once.** With the receiver idle, open **Mods → OpenIPC** and import `gs.key` under **接收配置**. Skip this if already paired to the same transmitter. **Saved** confirms the upload. A live picture confirms the match.

4. **Start receiving.** Open **Status**, choose **Switch** and confirm **OpenIPC**. The initial setting is **CH161 (5805 MHz), 20 MHz**. You can adjust both under **Tinkerglass → Mods → OpenIPC** while waiting for video. The picture appears after a validated WFB session and a complete frame.

**To change sources**, choose the target in **Status → Switch**. OpenIPC finishes recording and releases the receiver and video layer before handing control to the new source. Select OpenIPC again and confirm to resume with the saved settings. Cancelling keeps the previous source running. Select your original DJI model to return to DJI with its pairing settings intact.

<details>
<summary><strong>Updating, starting at power-on or removing the mod</strong></summary>

- **Update** by adding the new ZIP with OpenIPC still selected. Check the version and any proposed removals in **Review** before installing.
- **Startup** is managed by Tinkerglass. If the client shows **Mods are stopped**, use **Start mods**. OpenIPC leaves **Start at power-on** unchanged.
- **Remove** just OpenIPC by deselecting it in **Add or remove mods** and reviewing the changes. The **More → Uninstall** action applies to the entire framework.

</details>

## Receiver settings

Start with **20 MHz**. At this width, OpenIPC combines all four N3 receive paths on the same channel. Changes on the goggles leave the transmitter untouched.

On the goggles, open **tinkerglass → Mods → OpenIPC** to set **Band**, **Frequency** and **Bandwidth**. The stock Transmission menu contains only DJI controls.

**During live video, the receiver waits for confirmation.** The card at the top shows the actual channel and width while you edit the fields below. Close the entire Tinkerglass console to confirm the final selection once. **Cancel** is selected by default. Cancel or Back keeps the original receiver and recording running. **Switch** interrupts video and starts listening on the new channel.

After the first picture on a channel, confirmation also applies during signal loss. While waiting for the first picture you can still tune directly in Tinkerglass. Returning to the original values or changing only **Record OSD** skips the prompt.

| Match on both ends | Bench profile |
| --- | --- |
| Primary channel | CH100–144 (5500–5720 MHz) or CH149–177 (5745–5885 MHz), in steps of four |
| Width | **20 MHz** with four receive paths by default. Experimental **40 MHz** uses two adjacent subchannels |
| PHY | MCS1, long guard interval, STBC 1, LDPC 1 |
| WFB-ng | Link ID `7669206`, radio port `0`, matching `gs.key` pairing file |
| Video | H.265 / HEVC Main, 8-bit, 1920 × 1080 at 60 fps, RTP payload type `97` |

**Which channel do I choose for HT40−?** If your transmitter reports `CH161 HT40-`, select **CH161 (5805 MHz)** and **40 MHz**. The N3 adds CH157 automatically. The pair is centered on 5795 MHz, while the menu shows the primary channel.

## Questions from the bench

<details>
<summary><strong>It says “Connecting” or the picture disappeared. What should I check?</strong></summary>

Leave OpenIPC selected. Confirm the transmitter is sending, then check the primary channel and width in **Tinkerglass → Mods → OpenIPC**. Check the WFB link ID, radio port and HEVC profile against the table. If you changed transmitters, import the matching `gs.key` pairing file while the receiver is idle. After a signal interruption the receiver waits for a decodable picture.

</details>
<details>
<summary><strong>What do the video indicators measure?</strong></summary>

The bitrate comes from HEVC data sent to the decoder. The quality bars reflect missing WFB fragments. They do not measure RSSI or a flight-control link. OpenIPC supplies no aircraft telemetry or camera controls.

</details>
<details>
<summary><strong>Can I record video or use Find My Drone?</strong></summary>

**Manual recording** uses the DJI Quick Bar and requires live video and a writable microSD card. Use the same button to stop. Automatic recording to the card is not implemented.

**Find My Drone** uses the stock background recorder. It starts after two seconds of stable OpenIPC video. **This can replace your previous Find My Drone clip** even if you never start a manual recording.

For the supported 1080p60 stream, OpenIPC requests 60 fps from the shared recorder when both recorders are idle. This fixes slow playback when the stock rate was 50 fps. The mod restores the previous rate after leaving OpenIPC once recording has stopped.

**Record OSD** under **Tinkerglass → Mods → OpenIPC** controls both recorders. Recording continues while you use the menus in either mode. Starting or stopping a manual recording leaves Find My Drone running.

- **On (default)** records the goggles screen, including the OSD and open menus.
- **Off** records camera video only, including anything the camera has already drawn. Choose this to keep the v0.4.22 recording format.

Set the switch before selecting OpenIPC. Changes during recording are saved for the next clip after both recorders stop. Stopping a manual recording alone may leave Find My Drone running. Your DJI recording preference stays unchanged.

After signal loss, open **Settings → Safety → Find My Drone**. If the item is gray, wait for the goggles to finish saving the clip and the text to brighten before pressing OK. The goggles determine the duration, usually around 30 seconds. Exit playback to resume reception on the same channel.

After a brief reconnection, the player may show a duration longer than the latest recording interval. Watch through the end to check the last images received.

</details>

## What has been tested

**v0.4.29 pre-release bench builds** ran on N3 firmware **01.00.1500** (41539), CH161, 20 MHz and 1080p60 HEVC. Live video resumed in 12 consecutive receiver restarts. Six starts triggered correction of a measured input offset. Across the sampled restart sessions, 1.54% of WFB fragments were missing before error correction and no RTP packets were reported lost afterward. The startup check took a median of 0.91 ms and at most 12.86 ms in these runs. Reception range and flight performance remain untested. For **01.00.0900** (29024), validation covered host tests and installation previews only.

**v0.4.28** was tested with a local release build on N3 firmware **01.00.1500** (41539), Tinkerglass `7cc0e64` and Analog 0.11.1. From **Status → Switch**, we selected Analog, switched to OpenIPC, then switched to Analog and back. Each source showed its own status row. On CH161 at 20 MHz the display counter averaged 59.84 and 60.02 fps over 40 and 60 seconds respectively. All 102 one-second samples showed live video. These short runs do not establish reception range or long-term signal stability. For **01.00.0900** (29024), we ran host tests and installation previews only.

**v0.4.27** was tested on an N3 running **01.00.1500** (41539), Tinkerglass `7a625d7` and Analog 0.11.1. The stock aircraft picker showed both OpenIPC and Analog. We started video on CH161, opened Status during reception, returned to DJI and started OpenIPC again. The 10 saved Find My Drone segments contained 1,783 frames over 29.72 seconds at 1080p60. For **01.00.0900** (29024), testing covered host tests and installation previews only.

**A v0.4.26 pre-release build** ran on N3 firmware **01.00.1500** (41539) with Tinkerglass `7a625d7`, CH161, 20 MHz and 1080p60 HEVC. We verified live video, a return to DJI and reception after switching back. After a clean stop, the 10 Find My Drone segments contained 1,743 frames over 29.05 seconds, all at 1080p60. The stock encoder returned to its original 50 fps setting. For **01.00.0900** (29024), this release was checked with host tests and installation previews only.

**v0.4.25 pre-release builds** ran on a stationary N3 with firmware **01.00.0900**, CH161, 20 MHz and 1080p60 HEVC. We verified activity on all four receive paths and ran a five-minute live video check with timing probes disabled. The viewer uses the panel refresh timing to shorten decoder waits. Two pictures can reach the same refresh, so some pictures may never appear on the panel. Reception range and flight performance remain untested.

**v0.4.24 pre-release builds** ran on an N3 with firmware **01.00.0900**, CH161, 20 MHz and 1080p60 HEVC. A manual recording contained 2,072 frames in 34.53 seconds. In Find My Drone playback, the recorded clock kept pace with the player. With the revised scheduler, median time from a complete picture entering the queue to decoder submission fell from 49.75 to 36.50 ms in Debug runs. This measures one stage of the video path. The release build also passed a separate live video and return-to-DJI check.

**v0.4.23 pre-release builds** were tested on an N3 stationary bench. Both Record OSD settings were checked in Find My Drone playback. The manual microSD recording with Record OSD on included the goggles' OSD and menus. Cancelling a change to the band, frequency or width kept the same receiver and background recording running, including during a delayed settings write. After confirming a switch to CH157 and tuning back to CH161 at 20 MHz, live video and background recording resumed.

**Find My Drone opened in all seven attempts from OpenIPC on N3 with the published v0.4.22 package.** We used firmware **01.00.0900**, channel 161 at 20 MHz. With the transmitter still off and the receive channel unchanged, a 27-second clip played to the end. On a second power cut of about ten seconds, live video and background recording resumed automatically after power returned.

After two 30-minute runs, we switched back to DJI O4 Air Unit and played a 28-second clip to the end through the stock menu. See the [stationary bench results](docs/bench-v0.4.22.md). We did not test flight.

Earlier N3 builds received live video on the internal receiver while the stock interface stayed active. On 0.4.14, video continued while brightness was changed and restored. On 0.4.18, matching both ends at 20 → 40 → 20 MHz brought the picture back after each change. Those short runs showed dropped frames.

**[Report a bench result](https://github.com/xixiha5230/tinkerglass-mod-openipc/issues/new)** with your firmware, mod version, transmitter profile, steps and what appeared in Status. Keep pairing files, recordings and full device reports private.

## Under the hood

The CEVA DSP reads signal samples directly from the N3 receiver. The M7 streams results over internal USB to the A55 for error correction. [wfb-ng](https://github.com/svpcom/wfb-ng) and [FFmpeg](https://ffmpeg.org/) recover the video stream, then the N3 hardware decoder feeds the stock video layer beneath the menus.

The [mod manifest](mod.json) uses schema 3 and targets [Tinkerglass SDK 1.10.0](https://github.com/tinkerglass-org/tinkerglass/tree/225afd69600212cc01c75268bb93a778d896824b) with `core.menu` and `core.display` 1.x.

Run `bash build.sh` for a release build. For latency and frame delivery measurements, run `bash build.sh --debug` and use the separate package under `dist/debug/`. See [build modes](CONTRIBUTING.md#build-modes).

[Follow a frame](docs/architecture.md#follow-a-frame) · [Build and contribute](CONTRIBUTING.md) · [Build checks](https://github.com/xixiha5230/tinkerglass-mod-openipc/actions/workflows/build.yml)

Built on [Tinkerglass](https://github.com/tinkerglass-org/tinkerglass), [OpenOFDM](https://github.com/OpenOFDM/openofdm) and [OpenN3Display](https://github.com/nitinbngowda/OpenN3Display). Maintained by [@xixiha5230](https://github.com/xixiha5230) · [AGPL-3.0-or-later](LICENSE) · [Credits and notices](NOTICE). Independent project, unaffiliated with DJI.
