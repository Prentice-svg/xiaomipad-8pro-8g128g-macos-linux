# Xiaomi Pad 8 Pro (8GB / 128GB, `piano`) Native macOS 27.3 Custom Edition (`v2.0.9`)

本仓库基于 [`counhopig/xiaomipad-8pro-macos-linux`](https://github.com/counhopig/xiaomipad-8pro-macos-linux) 构建，针对 **小米平板 8 Pro（SM8750 / `piano`，8GB RAM / 128GB UFS，BOE `p81 35-02-0b` 面板，HyperOS `OS4.0.6.0`）** 进行了全链路深度定制与实机验证。

---

## 核心改进与实机验证清单（`v2.0.9`）

1. **外接 Type-C → DisplayPort 4K 120Hz / 5K / DSC 1.2 / HBR3**
   - 移植 `Widebus (2px/clk)`、`VESA DSC 1.2 (dce_2)`、`HBR3 (8.1 Gbps/lane)`、`3nm PLL_IVCO (0x07)` 及 `mx.lvl` TURBO 供电投票（`sm8750_rpmh_proxy_arc`）。
   - 修复外接显示器 `UBWC (ubwc=192)` 压缩帧格式与镜像模式居中子矩形裁剪，实机 2560×1440 / 4K 外接输出 `0` 欠载、`0` AUX 错误。
2. **动态刷新率（60 / 90 / 120 / 144 Hz + AVR 60 Hz 静态降频）**
   - 支持状态栏 `PianoStatus` 实时切换 `60 / 90 / 120 / 144 Hz` 及空闲 2 秒 AVR 降频省电。
3. **内置摄像头 & 硬件视频编解码**
   - `Sm8750Camera` 前后摄预览就绪；`Sm8750Video`（Iris VPU 3.5）支持剪映等应用软硬解与损坏帧非致命恢复。
4. **认证与权限弹窗（`KeyStoreStandIn` / ACM SecureToken）**
   - 启用 `acm_fastsim=1` 与软件密钥库支持，`sudo`、应用权限弹窗及密码输入界面可正常认证。
5. **EldenKeyboard `v3.5` 触摸键盘（[源码](userland/elden-keyboard/)）**
   - 锁屏界面自动唤起与退出；通过 `IOHIDUserDevice` Report ID 3（`Consumer 0x0C:0x029D`）注入原生硬件 `Fn` / `Option` 修饰键，完整支持豆包输入法等语音输入快捷键。
6. **开机提速 30 秒（~62s → ~32s）与 WebKit 稳定性**
   - 原地无损补建 `Apple_APFS_ISC` `iSCPreboot` 卷，消除 `apfs_boot_util` 30 秒超时等待；缩短 `UniXNU` 菜单超时至 `2s`；为 `WebKit.WebContent` / `EnhancedSecurity` / `CaptivePortal` 关闭 `GIGACAGE_ENABLED`；移植 GPU 唤醒防 `1100 MHz` 棘轮锁定修复（`A830Governor.h`）。
7. **可逆软件更新与小红点开关（[scripts/piano-ota-control.sh](scripts/piano-ota-control.sh)）**
   - 支持一键禁用/恢复 macOS 后台 OTA 更新并清除“系统设置 / 程序坞”小红点（`disable` / `enable` / `clear-badge` / `status`）。
8. **开启 `SC8541` 2:1 电荷泵快充（`piano-power-cp=1`）**
   - 将 `piano-power-cp` 加入 DarwinBoot `CommandLine` 头部白名单并默认启用，支持标准 11V/5A PPS 直充（最高 ~45–50W）及并行 Buck。

---

## 上游致谢（Upstream Credits）

- [`counhopig/xiaomipad-8pro-macos-linux`](https://github.com/counhopig/xiaomipad-8pro-macos-linux) — 主仓库与 100% Linux 可复现构建/无损安装框架
- [`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro) — 原生 DSC 模式提升、GPU Governor 唤醒修复与 WebKit Gigacage 方案
- [`yzddmr6/onepluspad-2pro-macos`](https://github.com/yzddmr6/onepluspad-2pro-macos) — SM8750 DP/DPU 4K120 / 5K / DSC 1.2 / Widebus / HBR3 核心实现
- Y700 / OPPO Pad Mini `EldenKeyboard` 原作者 — 悬浮触摸键盘 UI 与拼音词库
