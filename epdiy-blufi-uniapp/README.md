# EPDIY BluFi 配网小程序（uni-app）

基于安信可开源微信 BluFi（`BlufiEsp32WeChat`）与乐鑫 EspBlufi 协议，移植为 **HBuilderX 可直接打开** 的 uni-app 项目，面向 EPDIY 墨水屏阅读器固件。

## 打开方式

1. 用 **HBuilderX** → 文件 → 打开目录 → 选择本目录 `epdiy-blufi-uniapp`
2. 在 `manifest.json` → 微信小程序配置里填入你的小程序 AppID（测试可用测试号）
3. 运行 → 运行到小程序模拟器 / 真机预览 → 发行上传

真机调试需在微信公众平台开通「蓝牙」相关权限（`scope.bluetooth` / 附近设备权限，按当前微信基础库要求配置）。

## 与固件配合

| 项目 | 值 |
|------|-----|
| 协议 | ESP BluFi |
| 服务 UUID | `0xFFFF` |
| 写特征 | `0xFF01` |
| 通知特征 | `0xFF02` |
| 设备广播名 | `BLUFI_` + 完整 STA MAC 12 位十六进制（如 `BLUFI_A1B2C3D4E5F6`） |

阅读器操作：

1. 系统设置 → **蓝牙配网** → 开始
2. 墨水屏显示带 MAC 的设备名后，手机打开本小程序（默认开启「无感自动连接」）
3. 扫描到匹配名后自动进入设备页；也可手动点选
4. 「配网」→ 选热点输入密码 → 开始配网
5. 成功后墨水屏显示「配网成功」与 IP

上次连接的设备名会记住，下次优先无感连同一台。

也可使用乐鑫官方 **EspBlufi** App（Android/iOS）连接同一设备。

## 目录

- `blufi/` — 协议封装（自安信可开源移植）
- `pages/index` — 扫描设备
- `pages/device` — 连接与配网
