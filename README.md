# OpenIPC for Tinkerglass

[中文说明](README.zh-CN.md) · [Download](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/latest) · [Architecture](docs/architecture.md) · [Build and contribute](CONTRIBUTING.md)

This [Tinkerglass](https://github.com/tinkerglass-org/tinkerglass) mod adds **OpenIPC** to the DJI Goggles N3 aircraft picker. The goggles receive WFB video on their internal radio, decode HEVC in hardware and keep the stock menus available. After setup, selection and tuning happen on the goggles.

> **Alpha · stationary bench only. Do not fly with this mod.** Selecting OpenIPC temporarily takes the radio away from DJI. Keep aircraft disconnected, provide stable power and cooling, and avoid running other radio mods. If the radio fails to return to DJI, a power cycle may be necessary.

| Requirement | Supported profile |
| --- | --- |
| Goggles | DJI Goggles N3 (`zv300`), firmware `01.00.0900`, build `29024` |
| Tinkerglass | Schema 3, SDK 1.10.0, `core.menu` and `core.display` 1.x |
| Radio | ANT2 + ANT3, HT20 by default. HT40 is experimental |
| Video | MCS1, long GI, STBC 1, LDPC 1, HEVC Main 8-bit, 1920×1080 at 60 Hz |
| WFB | Link ID `7669206`, radio port `0`, RTP payload type `97`, matching 64-byte `gs.key` |

## Install or update

1. Download **`tinkerglass-mod-zv300.zip`** from the [release](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/latest). Keep it intact. Verify the [checksum and provenance](CONTRIBUTING.md#verify-a-release) before installing.
2. Connect N3 in the Tinkerglass client. For local ZIPs, enable **More → Developer mode → Show and install untrusted mods** for this session if required.
3. Open **Mods → Add or remove mods → Add Mod from ZIP file**. Select the ZIP, choose **Review** and confirm the proposed changes. Keep any other mods you want installed. Choose **Install** and wait for the client to report a healthy session.
4. For first use or a new transmitter, open **Mods → OpenIPC** while the receiver is idle. Import the matching ground-station `gs.key`. An existing pairing can be reused. A successful import confirms the file transfer only.

Tinkerglass manages installation, upgrades and removal. To uninstall, deselect OpenIPC and review the changes. This repository ships only the Mod ZIP. There is no separate installer or host service.

## Use the goggles

- Select **Status → Switch Aircraft → OpenIPC** and confirm. The initial setting is **CH161 (5805 MHz), 20 MHz**. The receiver waits for an authenticated session and a complete keyframe. Loss of signal keeps OpenIPC selected.
- In **Transmission → Pilot**, choose the transmitter's **primary** channel and width, then confirm. The receiver retunes in place. Supported channels are 100–144 and 149–177 in steps of four. For HT40, select the same primary channel. The mod pairs it with the adjacent 20 MHz channel. It never configures the transmitter.
- Use the stock Quick Bar for brightness and defogging. To return the radio, confirm a DJI model in **Switch Aircraft**.

## Limits of this release

The stock Quick Bar recording path requires live video and a writable microSD card. Recording and album playback still need on-device verification. **Find My Drone does not receive new OpenIPC clips.** The mod supplies no flight telemetry or camera controls.

The standalone v0.4.20 release has automated build, stream and installation-plan checks. It has not been validated on physical goggles. [Report an issue](https://github.com/xixiha5230/tinkerglass-mod-openipc/issues) with versions, settings and reproducible steps. Keep keys, recordings and full device reports private.

Maintained by [@xixiha5230](https://github.com/xixiha5230). See [LICENSE](LICENSE) and [NOTICE](NOTICE) for licensing and upstream credits. This is an independent project, unaffiliated with DJI.
