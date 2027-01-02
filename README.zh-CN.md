<p align="center">
  <img src="docs/images/openipc-n3.svg" width="100%" alt="通过 Tinkerglass 模组，OpenIPC 相机与 N3 眼镜直接无线连接">
</p>

<h1 align="center">让 DJI Goggles N3 直接接收 OpenIPC 图传</h1>

<div align="center">

在原厂「选择机型」里选 OpenIPC，N3 就能用自带天线接收 WFB-ng 图传，硬件解码 1080p HEVC。无需外接网卡，也不用电脑转发视频。

**[English](README.md)** · **[下载 v0.4.29](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/tag/v0.4.29)** · [首次出画](#首次出画) · [接收参数](#接收参数)

</div>

> [!WARNING]
> **Alpha 版仅供静止台架测试，禁止用于飞行。** OpenIPC 会在当前台架会话中临时使用 N3 内置接收链路。请让飞行器保持断电，保持设备供电与散热，并关闭其他无线模组。若切回 DJI 失败，可能需要关机再开机。
>
> **测试前请先备份需要保留的「找飞机视频」。** OpenIPC 收到稳定图传 2 秒后，原厂后台录像就可能覆盖上一个片段，即使没有插入 microSD 卡或手动开启录像。

## 戴上眼镜，怎么用？

在 **Tinkerglass → Mods → OpenIPC** 里设置接收参数，在 **状态 → 切换** 里选图传来源。下面是 N3 设置页和原厂机型列表。

<table>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/openipc-settings.png" width="100%" alt="Tinkerglass 的 OpenIPC 设置，显示 CH161、20 MHz 和 Record OSD 已开">
      <br><strong>1 · 匹配发射端</strong><br>
      选择频段、主信道和带宽。用 <b>Record OSD</b> 控制录像是否包含眼镜菜单和 OSD。
    </td>
    <td width="50%" align="center" valign="top">
      <img src="docs/images/select-aircraft.jpg" width="100%" alt="原厂选择机型列表，OpenIPC 位于 DJI O4 Air Unit Pro 下方，右侧带绿色对勾">
      <br><strong>2 · 选择 OpenIPC</strong><br>
      在「状态」页选右上角的「切换」，进入「选择机型」，找到 OpenIPC 并确认。
    </td>
  </tr>
</table>

在「状态」页看到「正在接收视频」旁的绿色对勾，表示眼镜正在显示视频。短时断流会保留当前图传选择。

<sub>设置页截自 v0.4.28，原厂列表截自 v0.4.19，后者的背景为 AI 生成的山湖插画。</sub>

<details>
<summary><strong>直播时怎样调亮度、开除雾？展开看原厂快捷栏</strong></summary>

在直播画面向后拨[五维键](https://dl.djicdn.com/downloads/DJI_Goggles_N3/DJI_Goggles_N3_User_Manual_en.pdf#page=15)，左右选择「屏幕亮度」或「眼镜除雾」，按下中键操作。

![原厂快捷栏中选中屏幕亮度，左侧为眼镜除雾和录像](docs/images/shortcuts.jpg)

</details>

## 首次出画

- **眼镜**仅支持 DJI Goggles N3（`zv300`）。v0.4.29 的同一个安装包支持 **`01.00.0900`**（`29024`）和 **`01.00.1500`**（`41539`）。
- **客户端**请选用明确列出 **Goggles N3** 的 [Tinkerglass](https://github.com/tinkerglass-org/tinkerglass) 版本。只列出 Goggles 3 的客户端无法安装本模组。
- **发射端**需要符合[下方参数](#接收参数)的 OpenIPC 设备，以及对应的 **64 字节配对文件 `gs.key`**。安装包不附带 `gs.key` 文件。

### 安装与配对

1. **下载模组。** 获取 [tinkerglass-mod-zv300.zip](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/download/v0.4.29/tinkerglass-mod-zv300.zip) 和 [SHA256SUMS](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/download/v0.4.29/SHA256SUMS)，[核对校验值与构建来源](CONTRIBUTING.md#verify-a-release)。保留 ZIP 原样，无需解压。

2. **用 Tinkerglass 安装。** 通过 USB 连接 N3，进入 **Mods → Add or remove mods → Add Mod from ZIP file**。若看不到 ZIP 入口，在 **More → Developer mode** 勾选 **Show and install untrusted mods**，仅对本次会话生效。选中 ZIP，点 **Review** 核对变更，保留其他需要的模组，再点 **Install**，等待显示 **Mods are running**。

3. **导入接收配置。** 在尚未启动接收时，打开 **Mods → OpenIPC → 接收配置**，选择 `gs.key`。已经配对过同一发射端可以跳过。**Saved** 表示文件已上传，配对是否成功以出画为准。

4. **开始接收。** 在眼镜的「状态」页选「切换」，确认 **OpenIPC**。首次默认 **CH161（5805 MHz）、20 MHz**。等待视频时也能在 **Tinkerglass → Mods → OpenIPC** 调整频率和带宽。WFB 会话验证成功并收到完整视频帧后，画面就会出现。

**切换图传** 时，在「状态 → 切换」直接选择目标。切出 OpenIPC 后，眼镜会先结束当前录像、释放接收器和视频层，再交给所选来源。再次选中 OpenIPC，确认后会按已保存的设置启动。取消不会打断原来的图传。切回 DJI 时选原机型即可，原有配对设置会保留。

<details>
<summary><strong>升级、开机加载与卸载</strong></summary>

- **升级**时保持 OpenIPC 勾选，添加新版 ZIP。在 **Review** 核对版本和其他模组的去留后再安装。
- **开机加载**由 Tinkerglass 管理。如果客户端显示 **Mods are stopped**，点 **Start mods**。OpenIPC 不会自行更改 **Start at power-on**。
- **只卸载 OpenIPC** 时，在 **Add or remove mods** 取消勾选 OpenIPC，核对后应用。**More → Uninstall** 会卸载整个框架。

</details>

## 接收参数

建议先用 **20 MHz**。在这个带宽下，OpenIPC 会同时使用 N3 的四路天线，合并从同一频道收到的信号。修改眼镜参数不会改变发射端配置。

在眼镜的 **tinkerglass → Mods → OpenIPC** 中调整 **Band**（频段）、**Frequency**（接收频率）和 **Bandwidth**（信道带宽）。原厂「图传」页只保留 DJI 自带选项。

**直播时，确认后才会切频。** 页面顶部显示眼镜实际接收的频道和带宽。可以一次改完频段、频率和带宽，完全退出 Tinkerglass 后，眼镜会请你确认最后一组参数。默认选中「取消」。按取消或返回，原频道和录像保持不变。选择「切换」会中断画面，眼镜将在新频道等待信号。

当前频道出过画后，即使暂时断流也需要确认。首次等待信号时仍可在 Tinkerglass 直接调频。改回原值或只改 **Record OSD** 都不会触发切换提示。

| 项目 | 台架配置 |
| --- | --- |
| 主信道 | CH100–144（5500–5720 MHz）或 CH149–177（5745–5885 MHz），组内步长为 4 |
| 带宽 | 默认 **20 MHz**，四路同频分集合并。实验性的 **40 MHz** 使用两个相邻子信道 |
| 物理层 | MCS1，长保护间隔（Long GI），STBC 1，LDPC 1 |
| WFB-ng | Link ID `7669206`，无线端口 `0`，匹配的 `gs.key` 配对文件 |
| 视频 | H.265 / HEVC Main，8 位，1920 × 1080，60 fps，RTP 载荷类型 `97` |

**发射端显示 CH161、HT40−，眼镜怎么选？** 选择 **CH161（5805 MHz）** 和 **40 MHz**。眼镜会自动配上相邻的 CH157。合并后的中心频率是 5795 MHz，菜单里按主信道选即可。

## 常见问题

<details>
<summary><strong>一直显示「连接 OpenIPC 中」，或者画面突然断了，怎么办？</strong></summary>

保持选中 OpenIPC，确认发射端正在发送视频。先在「Tinkerglass → Mods → OpenIPC」核对主信道和带宽，再按上表检查 WFB 的 Link ID、端口和视频格式。如果换了发射端，先退出接收，再导入匹配的 `gs.key` 配对文件。信号恢复后，眼镜会等到下一幅能解码的完整画面。

</details>
<details>
<summary><strong>右下角的码率和信号格代表什么？</strong></summary>

码率来自送进解码器的 HEVC 视频数据，信号格反映 WFB 分片的丢失情况。它们无法表示射频信号强度（RSSI）或遥控链路质量。当前没有飞行遥测和相机参数控制。

</details>
<details>
<summary><strong>能录像、回看或使用「找飞机」吗？</strong></summary>

**普通录像**使用原厂快捷栏手动开始和停止，需要有效视频和可写的 microSD 卡。目前没有接入自动开录。

**找飞机视频**使用 DJI 原厂后台录像。OpenIPC 收到稳定图传 2 秒后，眼镜会自动开始录制。**即使没有手动录像，也可能替换上一次的找飞机片段。**

在支持的 1080p60 图传下，OpenIPC 会等两种录像都空闲后，把共用录像器设为 60 fps，修复原厂 50 fps 设置导致回放变慢的问题。退出 OpenIPC 后，等录像停止再恢复原帧率。

手动录像和找飞机视频共用 **Tinkerglass → Mods → OpenIPC → Record OSD** 这一个开关。打开、操作或关闭菜单都不会停录，手动开停普通录像也不会打断后台录像。

- **开（默认）** 录下眼镜画面，包含眼镜端 OSD 和打开的菜单。
- **关** 只录相机传来的画面，保留相机已叠加的信息。希望沿用 v0.4.22 录像方式时选这一档。

建议在进入 OpenIPC 前设置。录制期间修改会先保存，等两种录像都停止后在下一段录像生效。找飞机可能仍在后台录制，只停止手动录像不一定会切换。这个设置不改变 DJI 模式的录像偏好。

断流后，在眼镜里打开 **设置 → 安全 → 找飞机视频**。如果这一项还是灰色，等眼镜保存好片段、文字变亮后再按确认。退出回放后，眼镜会继续在原频道等待图传，无需切回 DJI。

原厂回放通常约 30 秒。短暂恢复图传后再次断流，播放器显示的时长可能超过最近一次录像的时间。可以看到片尾再确认最后收到的画面。

</details>

## 实际验证到了哪一步？

**v0.4.29 发布前台架版**在 N3 固件 **01.00.1500**（41539）、CH161、20 MHz 和 1080p60 HEVC 下实测。连续 12 次重新启动接收器均恢复出画，其中 6 次检测并修正了输入偏置。采样期间，纠错前 WFB 分片缺失率合计 1.54%，纠错后没有记录到 RTP 丢包。启动检查耗时中位数为 0.91 ms，最长为 12.86 ms。尚未验证接收距离和飞行表现。旧固件 **01.00.0900**（29024）本次通过主机测试和安装预演。

**v0.4.28** 普通构建在 N3 固件 **01.00.1500**（41539）、Tinkerglass `7cc0e64` 和 Analog 0.11.1 上实测。通过「状态 → 切换」从模拟图传进入 OpenIPC，再切回模拟图传并重新进入 OpenIPC。状态页随图传切换，显示当前来源的内容。CH161、20 MHz 下，两轮分别采样 40 秒和 60 秒，显示计数平均为 59.84 和 60.02 帧每秒。按秒采集的 102 个样本均有画面。这两轮短测无法判断接收距离和长期信号稳定性。旧固件 **01.00.0900**（29024）本次仅做了主机测试和安装预演。

**v0.4.27** 在 N3 固件 **01.00.1500**（41539）、Tinkerglass `7a625d7` 和 Analog 0.11.1 同时安装的环境下实测。原厂「选择机型」里能同时看到 OpenIPC 和 Analog。在 CH161 出画后，直播中能打开「状态」，切回 DJI 后再选 OpenIPC 也能恢复出画。「找飞机」保存了 10 段 1080p60 录像，共 1,783 帧、29.72 秒。旧固件 **01.00.0900**（29024）本次通过主机测试和安装预演，未降级重测。

**v0.4.26 发布前测试版**在 N3 固件 **01.00.1500**（41539）和 Tinkerglass `7a625d7` 上实测。使用 CH161、20 MHz、1080p60 HEVC，确认直播、返回 DJI 和重新出画。正常退出后，逐段读取「找飞机」的 10 个录像文件，共 1,743 帧、29.05 秒，均为 1080p60。退出后原厂编码器恢复到原来的 50 fps。旧固件 **01.00.0900**（29024）本次通过主机测试和安装预演，未降级重测。

**v0.4.25 发布前测试版**在 N3 静止台架上使用固件 **01.00.0900**、CH161、20 MHz 和 1080p60 HEVC。已确认四路天线均有接收数据，关闭性能诊断后另做了 5 分钟直播验证。播放器会根据屏幕刷新时刻缩短等待解码的时间。相邻两帧可能赶上同一次刷新，屏幕只显示其中一帧。尚未验证接收距离和飞行表现。

**v0.4.24 发布前测试版**在 N3 静止台架上使用固件 **01.00.0900**、CH161、20 MHz 和 1080p60 HEVC。手动录像共 2,072 帧，时长 34.53 秒。「找飞机视频」回放时，画面里的时钟与播放进度同步。调整调度后，诊断版从完整画面入队到提交解码的耗时中位数从 49.75 ms 降至 36.50 ms。这是眼镜内部一个环节的测量结果。普通构建另行验证了直播和切回 DJI。

**v0.4.23 发布前测试版**在 N3 静止台架上验证了「找飞机视频」的两档 Record OSD。开启后，手动录到 microSD 卡的视频也包含眼镜端 OSD 和菜单。取消频段、频率或带宽修改时，接收进程保持不变，后台录像持续运行，延迟写入配置时也通过了这项检查。确认切到 CH157 后，调回 CH161、20 MHz，直播和后台录像自动恢复。

**v0.4.22 发布包在 N3 上从 OpenIPC 打开「找飞机视频」7 次，均成功。** 使用固件 **01.00.0900**，CH161、20 MHz。发射端保持断电、眼镜保持原频道时，27 秒的录像完整播完。第二次断电约 10 秒后重新上电，无需操作眼镜，直播和后台录像自动恢复。

两轮各 30 分钟的接收测试结束后，切回 DJI O4 Air Unit，原厂入口的 28 秒录像也完整播完。详见[静止台架实测记录](docs/bench-v0.4.22.zh-CN.md)。本轮未做飞行测试。

早期开发版已在 N3 上用内置射频接收 OpenIPC，原厂菜单全程运行。0.4.14 直播时调高亮度再调回，画面持续更新。0.4.18 将收发两端从 20 MHz 切到 40 MHz，再切回 20 MHz，每次匹配后都恢复了画面。短测中仍观察到掉帧。

欢迎[反馈台架结果](https://github.com/xixiha5230/tinkerglass-mod-openipc/issues/new)。请写明固件、模组版本、发射参数、操作步骤和「状态」页提示。请勿上传配对文件、录像或完整设备报告。

## 视频怎么进到眼镜里？

CEVA DSP 直接读取 N3 接收链路的采样数据。M7 通过内部 USB 把处理结果送到 A55 纠错。[wfb-ng](https://github.com/svpcom/wfb-ng) 和 [FFmpeg](https://ffmpeg.org/) 还原视频流，再由 N3 硬件解码，画面显示在原厂菜单下方的视频层。

[模组清单](mod.json)采用 Schema 3，适配 [Tinkerglass SDK 1.10.0](https://github.com/tinkerglass-org/tinkerglass/tree/225afd69600212cc01c75268bb93a778d896824b)，依赖 `core.menu` 和 `core.display` 1.x。

本地运行 `bash build.sh` 默认构建正式包。需要采集延迟和掉帧数据时，运行 `bash build.sh --debug`，诊断包单独输出到 `dist/debug/`。[构建模式说明](CONTRIBUTING.md#build-modes)

[跟随一帧视频看架构](docs/architecture.md#follow-a-frame) · [构建与贡献](CONTRIBUTING.md) · [自动构建](https://github.com/xixiha5230/tinkerglass-mod-openipc/actions/workflows/build.yml)

项目基于 [Tinkerglass](https://github.com/tinkerglass-org/tinkerglass)、[OpenOFDM](https://github.com/OpenOFDM/openofdm) 和 [OpenN3Display](https://github.com/nitinbngowda/OpenN3Display)，由 [@xixiha5230](https://github.com/xixiha5230) 独立维护，与 DJI 无隶属关系。[AGPL-3.0-or-later](LICENSE) · [署名与许可声明](NOTICE)
