# BluFi 配网联调说明

固件已从「ESP BLE Provisioning / wifi_prov」切换为 **ESP BluFi**，与安信可微信小程序、乐鑫 EspBlufi、本仓库 uni-app 互通。

## 固件

- 组件：`components/net_blufi`
- 开关：系统设置 → **蓝牙配网**
- 广播名：`BLUFI_` + 完整 STA MAC（12 位十六进制，如 `BLUFI_A1B2C3D4E5F6`）
- GATT：服务 `0xFFFF`，写 `0xFF01`，通知 `0xFF02`
- 配网成功拿到 IP 后可局域网传书；长按 SELECT 退出配网页会停 BluFi

编译产物：`build/epd_bringup.bin`。插上板子后：

```text
idf.py -p COMx flash
```

## uni-app 小程序

路径：`../epdiy-blufi-uniapp`

1. HBuilderX 打开该目录
2. `manifest.json` 填微信 AppID
3. 运行到微信开发者工具 / 真机
4. 阅读器进入蓝牙配网后，小程序自动搜 `BLUFI_`+MAC 并无感连接（可关）

也可继续用乐鑫 **EspBlufi** App。
