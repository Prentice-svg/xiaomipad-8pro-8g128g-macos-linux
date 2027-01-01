# Xiaomi Pad 8 Pro (8GB / 128GB, `piano`) Native macOS 27.3 Custom Edition (`v2.4.0-custom`)

本仓库基于 [`counhopig/xiaomipad-8pro-macos-linux`](https://github.com/counhopig/xiaomipad-8pro-macos-linux) 构建，针对 **小米平板 8 Pro（SM8750 / `piano`，8GB RAM / 128GB UFS，BOE `p81 35-02-0b` 面板，HyperOS `OS4.0.6.0`）** 进行了全链路深度定制、上游特性融合与实机验证。

> **免责声明**：本仓库仅包含开源源码、构建脚本与补丁，不包含任何 Apple 专有文件、系统镜像、个人 Goodix 指纹私有资产、`BOOT.BIN` 或已签名的私有二进制。

---

## `v2.4.6-custom` 增量更新（TurnipMetal `1.2.0` + 一加 `v1.2.0` 省电 + 上游 `v2.4.6` 修复）

- **P0 休眠 / 充电 / 相机 / 温控 / 内核**：
  - `DpuSlices.cpp`：移除 `gColdVotes.bound_ms = 100` 100 ms 锁超时（同步一加 `d6c852e`），并发布 `sm8750-dpu-power-down`，修复开机时相机/视频持锁导致整晚睡眠被取消的问题。
  - `tools/build-support/desktop.py`：移除默认 `accessibility_keyboard=True`，根治冷启动弹出黑色辅助功能键盘。
  - `PianoPower` / `McaPump` / `ChargeCell`：同步 `counhopig v2.4.5` `#253`（5V/3A 初始 RDO 允许小米 67W MiPPS 探测）、`#256`（PPS `cc->cv` 前分阶段卸载并联 Buck）、`#979` 关机退出快充，并合入一加 `6bf26fb`（弱电源不误判停充），同时完整保留 `W-414` 插线取消睡眠。
  - `Sm8750Camera`：同步 `counhopig v2.4.6` `#264/#267`（停流复查 `ldoi1`、复用 MCLK PLL0 待机、限制 RAW 回退）。
  - `Sm8750Thermal`：同步 `counhopig v2.4.6`（50 ms 输入提频窗口、90 s 开机限频、`cpuSoftFastMilliC`）。
  - `kernel/patches`：补齐 `arm64-serial-first-boot.patch`、`arm64-read-boot-guard-in-kernel.patch` 与 `vm-contiguous-pages-for-a-memory-entry.patch`。
- **P1 图形升级与省电优化**：
  - `TurnipMetal` 升级至 **`1.2.0`**（`13d1782c`，停顿免重映射、增量驻留集、`GpuMemoryShort` 回收），`sm8750-gpu-idle-ms` 默认调回 `1000 ms`。
  - 移植一加 `82d31ab`（`sm8750-wifi-supplicant` 改用 `poll()` 休眠等端口事件），同步 `counhopig v2.4.6` 蓝牙 `rx_backpressure` 与 USB Apple HID 优先匹配，清理未被引用的死代码 `DpuTiming.h`。
- **P2 打包、整包签名与 OTA 加固**：
  - 新增 SIP 安全 `org.piano.securetoken-disable` LaunchDaemon（`UniXNU 68ce043`），修复系统设置修改账户密码。
  - `desktop.py` 自动打入 `elden-keyboard`、`piano-unlock` 与 `wallpaper` 到 `/opt/piano/share/`；`utilities.py`/`diag`/`menubar` 启用整包签名（`counhopig f5edc98`）。
  - `tools/piano-ota/update-from-github.sh` 校验 `PARTLABEL=esp_piano`、保留既有 `BOOT.PREV.BIN` 并同步写入 `BOOT.PREV.ID`。

---

## 核心改进与实机验证清单（`v2.4.0-custom` / `BOOT-v233-pinlock`）

### 新增与升级特性（相比 `v2.0.9`）

1. **同步 `counhopig v2.4.0` 全栈更新（P0）**
   - **Wi-Fi 7（WCN7860）**：16 路 MSI 中断、`en0` 零额外拷贝 TX DMA、SPI 140 断链保护（PARF 掩码与出站阻断）、独立可选空闲节能（ASPM L1 / MHI M2 / IMPS）、多线程扫描游标隔离、AWDL MPDU 元数据修复、`HandshakeTimeout.h` 单调时钟 M1 握手超时。
   - **显示与图形**：TurnipMetal 1.1.0、线性光空间夜览（SM8750 DPU UCSC）、**5 档 120 Hz Retina HiDPI**（`1280×854` / `1422×949` / `1600×1068` / `1829×1221` / `2133×1424`，`DisplayVendorID-610/DisplayProductID-8750`）、`PianoStatus` 菜单栏支持当前会话切换刷新率与硬件/指纹状态卡片。
   - **相机与多媒体**：`CameraDenoise.h` ARM64 NEON 420v 降噪（保留 `BuiltInWideAngleCamera` 标识）、视频编码器退出收尾修复（`einv`）、关键帧间隔取严格限制。
   - **系统与热控**：前 45 秒开机睿频限频与 90°C 软降频、解锁后电源键+音量减键松开截图、`piano-persist` / `project-links` 日志移出控制台并 1 MiB 轮转、`Sm8750Adsp` MDT 解析失败释放句柄。
2. **Goodix `gf3656zs1` 侧边指纹（Touch ID）端到端打通**
   - `boards/piano/board.toml` 预留 1 MiB sub-4 GiB `darwinboot-memory-outside-kept`（`0x9f700000..0x9f800000`）作为 QTEE Payload 物理连续池。
   - `PianoFingerprintQtee.{h,cpp}` 预分配回调/FS 缓冲区并在 `Qtee::destroy()` 中回收复用 12 MiB `stagedTa_`，彻底解决锁屏/休眠后重载 `gfpia.mdt` 报 `QTEE -12`（`-ENOMEM`）的问题。
   - `tools/build-support/kernel.py` 补齐 `ArmCpu` 三个平台补丁（`spi-counts` / `secondary-state` / `spi-restore`），确保干净内核链接零未定义符号。
   - **隐私要求**：Goodix 固件与校准资产（`private-fp-assets/`）须由机主从本机提取并严格保存在仓库外，通过 `userland/fingerprint/install.sh` 部署；支持 `sudo` 指纹与锁屏 PAM。
3. **统一 6 位 PIN 锁屏 & 清除冷启动黑色辅助功能键盘**
   - `userland/fingerprint/piano_lock_agent.c` 优先调用 `SACSwitchToLoginWindow()` 替代 `SACLockScreenImmediate()`，使**冷启动、手动锁屏与休眠唤醒统一使用 EldenUnlock 液态玻璃 6 位大按钮 PIN 界面**（避免无键盘密码框卡住用户）。
   - 支持搭配只读 `Project` 卷环境下的 `org.piano.no-black-osk` 守护拦截 `LoginWindow` 域自动拉起的 `Assistive Control` 黑键盘，保留桌面 `EldenKeyboard.app` 正常使用。
4. **移植 `lenzhang v1.3.3` 通用高价值修复（P1 #1 & #3）**
   - **Apple ID 本机密码校验修复（`W-416`）**：在 `KeyStoreStandIn.cpp` 中补齐 `kSelVerifyPassword = 42`、`kCapVerify`（`com.apple.keystore.device.verify`）、`acmReadPassword()`（`kCmdContextGetData 0x29`）与 `acmAddPassphraseCredential()`，解决登录 Apple 账户时误报本机密码错误。
   - **插线取消即将进入的睡眠（`W-414`）**：`PianoPower.cpp` + `McaWorker.inc` 记录睡眠交接前的插线状态，进入睡眠途中插入充电器自动调用 `cancelSystemSleep()` 取消本次睡眠。
   - **静态壁纸跨桌面/锁屏持久化（`W-411`）**：新增 `userland/wallpaper/`（`piano-wallpaper-sync`、`still-wallpaper.py`、`still-wallpaper.sh`、`org.piano.wallpaper-sync.plist`），阻止静态壁纸回退为 4K 航拍视频。
   - **纯手持交互增强（`W-403`）**：
     - `PianoTouch` 集成 `TouchTrackpad.h` 全屏虚拟触控板模式（绑定 `AppleMultitouchDevice` `LocationID=0x50544d00`，支持 11 项系统多指手势），**为避免手持误触，默认关闭四指双击自动切换**，保留 `sudo sysctl -w machdep.piano_touch_mode=0|1` 手动切换；
     - `userland/osk/` 合入 `TouchAssist.{h,m}`、`TouchAssistObjc.h`、`TouchMini.h`（选字水滴 + 液态玻璃复制粘贴悬浮条 + 三指下滑）。
5. **音频 / 休眠 / NPU / 触控笔基础能力（延续自前序定制）**
   - 移植 `Project-SunUEFI` FourSemi VI / Dolby DAP / 双麦 DSP 调音框架与coupled subgraphs 管理。
   - 增强 `s2idle` 唤醒时间同步、恢复阶段 GIC SPI 还原、电源键与 CDSP 重启保护、`PianoCdsp`/`PianoFastrpc` 驱动与 `dsp_a` ext4 staging。
   - Focus Pen 蓝牙压感融合与四向旋转自适应物理音量键（`VolumeOrientation.h`）。

### 延续保留的核心能力（来自 `v2.0.9`）

1. **外接 Type-C → DisplayPort 4K 120Hz / 5K / DSC 1.2 / HBR3**
   - `Widebus (2px/clk)`、`VESA DSC 1.2 (dce_2)`、`HBR3 (8.1 Gbps/lane)`、`3nm PLL_IVCO (0x07)` 及 `mx.lvl` TURBO 供电投票；修复外接 `UBWC (ubwc=192)` 压缩帧格式与镜像模式居中子矩形裁剪。
2. **动态刷新率（60 / 90 / 120 / 144 Hz + AVR 60 Hz 静态降频）**
   - 状态栏 `PianoStatus` 实时切换刷新率，空闲 2 秒 AVR 降频省电。
3. **内置摄像头 & 硬件视频编解码**
   - `Sm8750Camera` 前后摄预览 + `Sm8750Video`（Iris VPU 3.5）软硬解与损坏帧非致命恢复。
4. **认证与权限弹窗（`KeyStoreStandIn` / ACM SecureToken）**
   - 启用 `acm_fastsim=1` 与软件密钥库支持，`sudo`、应用权限弹窗及密码输入界面可正常认证。
5. **EldenKeyboard `v3.5` 触摸键盘（[源码](userland/elden-keyboard/)）**
   - 通过 `IOHIDUserDevice` Report ID 3（`Consumer 0x0C:0x029D`）注入原生硬件 `Fn` / `Option` 修饰键，支持语音输入快捷键。
6. **开机提速与 WebKit 稳定性**
   - 原地补建 `Apple_APFS_ISC` `iSCPreboot` 卷，缩短菜单超时至 `2s`；关闭 WebKit `GIGACAGE_ENABLED`；GPU 唤醒防 `1100 MHz` 棘轮锁定修复。
7. **可逆软件更新与小红点开关（[scripts/piano-ota-control.sh](scripts/piano-ota-control.sh)）**
   - 支持一键禁用/恢复 macOS 后台 OTA 更新并清除小红点（`disable` / `enable` / `clear-badge` / `status`）。
8. **`SC8541` 2:1 电荷泵快充（`piano-power-cp=1`）**
   - 默认启用标准 11V/5A PPS 直充与并行 Buck。

---

## 说明与已知边界

- 只读挂载的 `Project` 分区（`/opt/piano/`）中部分用户态组件（`PianoCameraExtension`、`TouchAssist`、`sm8750-wifi-supplicant`、`piano-persist`/`project-links`）需在重建 `Project` 镜像后生效；其余内核与 `/private/var/piano/` 组件均已随源码与 `BOOT-v233-pinlock` 实机生效。
- 所有含代码签名要求的 arm64e 用户态二进制均须在 Linux 构建容器中以 4 KiB 页对齐签名（`page=4096 bad=0`）并将 CDHash 加入 TrustCache。
- **安全提醒**：请勿对 `boot_a`/`boot_b` 执行 `fastboot flash`；始终通过 `fastboot boot installer.img` 写入 `EFI/DARWIN/BOOT.BIN`。

---

## 上游致谢（Upstream Credits）

- [`counhopig/xiaomipad-8pro-macos-linux`](https://github.com/counhopig/xiaomipad-8pro-macos-linux) — 主仓库与 100% Linux 可复现构建/无损安装框架（`v2.4.0`）
- [`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro) — `W-416` Apple ID 校验、`W-414` 插线取消睡眠、`W-411` 静态壁纸同步、`W-403` `TouchTrackpad` / `TouchAssist`、DSC/GPU Governor 修复
- [`mccding/Snapdragon8Elite-Hackintosh`](https://github.com/mccding/Snapdragon8Elite-Hackintosh) — Goodix 指纹 ABI v2 / 用户态框架（PR 18）
- [`slwyts/Project-SunUEFI`](https://github.com/slwyts/Project-SunUEFI) — FourSemi VI / Dolby DAP 调音参考
- [`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos) — SM8750 DP/DPU 4K120 / 5K / DSC 1.2 / Widebus / HBR3 核心实现
- Y700 / OPPO Pad Mini `EldenKeyboard` / `EldenUnlock` 原作者 — 悬浮触摸键盘 UI 与 PIN/手势解锁插件
