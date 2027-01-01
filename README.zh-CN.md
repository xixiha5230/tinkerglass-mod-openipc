# Tinkerglass 的 OpenIPC 模块

[English](README.md) · [下载发行包](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/latest) · [架构说明](docs/architecture.md) · [构建与维护](CONTRIBUTING.md)

在 DJI Goggles N3 的原厂「状态 → 切换飞行器」列表中增加 **OpenIPC**。眼镜通过内置射频接收 WFB 视频，用硬件解码 HEVC。安装和导入密钥完成后，可以脱离电脑切换图传、调整频率和带宽。

> **Alpha，仅供静止台架验证，禁止用于飞行。** 切换到 OpenIPC 后，DJI 链路会暂时失去射频资源。请断开飞行器，保持供电和散热，不要同时运行其他接管射频的模块。若切回 DJI 失败，可能需要关机再开机。

| 项目 | 支持范围 |
| --- | --- |
| 眼镜 | DJI Goggles N3，`zv300`，固件 `01.00.0900`，内部版本 `29024` |
| Tinkerglass | Schema 3，SDK 1.10.0，依赖 `core.menu` 和 `core.display` 1.x |
| 射频 | ANT2 + ANT3，默认 20 MHz，40 MHz 为实验支持 |
| 图传 | MCS1，长 GI，STBC 1，LDPC 1，HEVC Main 8 位，1080p60 |
| WFB | Link ID `7669206`，无线端口 `0`，RTP 载荷类型 `97`，匹配发射端的 64 字节 `gs.key` |

## 安装、升级与卸载

1. 从[发行页面](https://github.com/xixiha5230/tinkerglass-mod-openipc/releases/latest)下载 **`tinkerglass-mod-zv300.zip`**，保持 ZIP 完整。安装前可以[核对校验值与构建来源](CONTRIBUTING.md#verify-a-release)。
2. 用 Tinkerglass 客户端连接 N3。若本地 ZIP 入口不可用，在 **More → Developer mode** 勾选 **Show and install untrusted mods**。这一设置仅对当前会话生效。
3. 进入 **Mods → Add or remove mods → Add Mod from ZIP file**，选中 ZIP。点击 **Review** 检查变更，保留其他要继续使用的模块。升级时应看到 OpenIPC 的更新项。点击 **Install**，等待客户端确认模块正常运行。
4. 首次配对或更换发射端时，在接收未启动的情况下进入 **Mods → OpenIPC → 接收密钥**，导入对应的地面端 `gs.key`。已有配对可以跳过。显示 **Saved** 只代表上传完成，配对成功以实际出画为准。

安装、升级和卸载都在 Tinkerglass 内完成。卸载时取消勾选 OpenIPC，核对变更后应用即可。无需额外安装器或电脑端常驻服务。

## 在眼镜里使用

- 在「状态 → 切换飞行器」选择 **OpenIPC** 并确认。初始配置是 **CH161（5805 MHz）、20 MHz**。等待 WFB 会话和视频关键帧期间仍可使用菜单。无信号时保持选中。
- 在「图传 → 飞手」选择发射端的**主信道**和带宽并确认，眼镜自动重新接收。可选 CH100–144 和 CH149–177，组内间隔 4。40 MHz 也选主信道，例如 CH161 对应 HT40−。眼镜不会改动发射端参数。
- 亮度、除雾继续使用原厂快捷栏。退出时在「切换飞行器」确认 DJI 机型。

## 当前限制

普通录像使用原厂快捷栏，要求有效画面和可写 microSD 卡。写卡和原厂相册回看仍需真机验收。**「找飞机」暂时不会生成新的 OpenIPC 片段。** 暂无飞行遥测和相机控制功能。

独立版 v0.4.20 的构建、视频处理和安装计划经过离线检查，尚未进行这版的真机验收。[反馈问题](https://github.com/xixiha5230/tinkerglass-mod-openipc/issues)时请附上版本、参数和复现步骤，避免上传密钥、录像或完整设备报告。

维护者为 [@xixiha5230](https://github.com/xixiha5230)。许可与上游署名见 [LICENSE](LICENSE) 和 [NOTICE](NOTICE)。本项目独立维护，与 DJI 无隶属关系。
