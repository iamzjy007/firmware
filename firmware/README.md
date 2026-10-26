# firmware —— 卖家 epdiy V7 板 + ED103TC2 点亮工程

基于 **官方 epdiy 2.1.3（`../epdiy`）+ ESP-IDF 5.x**，不依赖卖家的 Arduino/epdiy v2.0.0 老库。
目标：用手头的卖家开发板把 ED103TC2 点亮、验证波形/VCOM，并为后续自绘 PCB 留好板级抽象。

```
firmware/
├── CMakeLists.txt                  # 引用 ../epdiy 作为组件
├── sdkconfig.defaults              # ESP32-S3 R8N16：16MB Flash + 8MB Octal PSRAM
├── main/
│   ├── main.c                      # 分 7 个阶段的点亮/波形验证程序
│   ├── Kconfig.projbuild           # VCOM、阶段间隔、是否循环等
│   └── firasans_12.h / _20.h       # 从 epdiy demo 拷来的字体
└── components/
    ├── board_seller_v7/            # 卖家板板级定义（无 PCA9555，GPIO46 控高压）
    │   ├── epd_board_seller_v7.c
    │   ├── include/board_seller_v7.h
    │   └── Kconfig
    └── display_ed103tc2/           # ED103TC2 屏定义（波形/总线速度/镜像可配）
        ├── epd_display_ed103tc2.c
        ├── include/display_ed103tc2.h
        ├── Kconfig
        └── waveforms/README.md     # 自定义 .wbf -> 头文件 的步骤
```

---

## 1. 环境安装（Windows）

本机目前 **没有** ESP-IDF（`IDF_PATH` 为空、无 `idf.py`），先装：

1. 下载 ESP-IDF Windows 离线安装器：<https://dl.espressif.com/dl/esp-idf/>
   选 **v5.3.x 或 v5.4.x**（epdiy 2.1.3 用了新版 `i2c_master` 驱动，需要 ≥ 5.2；不要装 6.x 预览版）。
2. 安装时勾选 ESP32-S3 目标即可，其余默认。装完桌面会有 `ESP-IDF 5.x CMD` / `PowerShell` 快捷方式。
3. 安装 USB 转串口驱动：板子若是 CH340 装 CH341SER；若走 ESP32-S3 原生 USB 则 Windows 自带即可。

> 只用命令行足够；想在 Cursor/VSCode 里点按钮的话再装 "ESP-IDF" 扩展，指向同一个 IDF 目录。

## 2. 编译 / 烧录 / 看串口

在 **ESP-IDF PowerShell** 里：

```powershell
cd d:\private\book\ebook\bible\epdiy\firmware
idf.py set-target esp32s3        # 只需一次，会按 sdkconfig.defaults 生成 sdkconfig
idf.py menuconfig                # 可选：见第 4 节
idf.py build
idf.py -p COM5 flash monitor     # COM 号在设备管理器看；Ctrl+] 退出 monitor
```

首次 build 要编译整个 IDF，5~10 分钟；之后增量很快。

## 3. 硬件接线检查（上电前）

| 信号 | 卖家板 GPIO | 说明 |
| --- | --- | --- |
| D0…D7 | 5, 6, 7, 15, 16, 17, 18, 8 | 低 8 位数据 |
| D8…D15 | 9, 10, 11, 12, 13, 14, 21, 47 | 高 8 位数据（16bit 屏必须接） |
| CKH（像素时钟） | 4 | |
| CKV | 48 | |
| STH | 41 | |
| LEH | 42 | |
| STV | 45 | |
| EPD 高压使能 | **46** | 卖家 `digitalWrite(46,1)`，menuconfig 可改 |
| I2C SDA / SCL | 39 / 40 | 默认不启用 |

以上与官方 `epd_board_v7.c` 完全一致（卖家板只是去掉了 PCA9555、没接 TPS65185 的 I2C）。

**VCOM**：板上有电位器的话，先用万用表把 VCOM 测点调到 **-1.23 V**（排线标签值），再接屏。VCOM 偏差大会导致整屏发灰或对比度差，但不会烧屏。

## 4. menuconfig 里能调什么

| 菜单 | 项 | 默认 | 何时改 |
| --- | --- | --- | --- |
| ED103TC2 10.3-inch display | Waveform | `ED097TC2` | 灰阶跳级/残影重 → 试 `ED047TC2`；拿到 .wbf 后选 `Custom` |
| | Bus speed | 11 MHz | 报 `0x400 EMPTY_LINE_QUEUE` 或竖条纹 → 降到 8~10 |
| | Mirrored | 关 | 屏上 "TL" 出现在右上角 → 打开 |
| Seller epdiy V7 board | PWR_EN GPIO | 46 | 上电后屏毫无反应且 46 脚无电平变化 → 换脚 |
| | Power settle ms | 50 | 第一帧发灰/有横纹 → 加到 100~200 |
| | Fixed temperature | 22 ℃ | 冬天/夏天残影明显时按实际室温改 |
| | Use TPS65185 I2C | 关 | 想验证软件 VCOM 是否可用时打开（失败会自动回退，不会卡死） |
| EPD bring-up test | VCOM mV | 1230 | 仅在 TPS I2C 可用时真正写入，否则只是串口提示 |
| | Skip partial test | 关 | 借用波形 DU 效果太差时先跳过 |
| | Loop forever | 开 | 关掉则跑一轮进深睡，测休眠电流 |

## 5. 串口日志与屏幕现象对照

固件按 7 个阶段跑，每个阶段串口打印 `[STAGE n] ...` 和 `expect: ...`：

| 阶段 | 屏幕应该看到 | 不对时优先怀疑 |
| --- | --- | --- |
| 1 CLEAR | 整屏闪黑白几次，最后全白 | 完全不动：GPIO46 / 高压电源 / FPC 没插好；只动一半：D8~D15 或 CKV/STV 接线 |
| 2 GRAYSCALE | 16 根竖条，左黑右白、均匀过渡，底部标 0~F | 灰阶跳级或倒序：波形不匹配 → 换波形；对比度低：VCOM |
| 3 GEOMETRY | 1px 边框贴边、两条对角线、四角 TL/TR/BL/BR 位置正确、中央圆 | TL 在右上 → 开 Mirrored；上下倒 → `epd_set_rotation(EPD_ROT_INVERTED_LANDSCAPE)`；边框缺失/错位 → 分辩率或 bus_speed |
| 4 TEXT | 清晰文字，无上一阶段残影 | 残影重：波形/VCOM/温度 |
| 5 PARTIAL | 进度条 0→100% 无整屏闪烁 | 有闪烁或拖影：借用波形的 DU 模式不匹配，先跳过 |
| 6 CHECKER | 大棋盘格、边缘锐利、黑块均匀 | 黑块不均：VCOM 或电源纹波 |
| 7 FULLCLEAR | 干净全白 | 有底纹：加一次 `epd_fullclear` 或换波形 |

常见错误码（`epd_hl_update_screen` 返回值）：

- `0x400 EPD_DRAW_EMPTY_LINE_QUEUE`：CPU 供线速度跟不上 → 降 bus speed。
- `0x80 EPD_DRAW_MODE_NOT_FOUND`：波形里没这个模式 → 换波形或改 mode。
- `0x100 EPD_DRAW_NO_PHASES_AVAILABLE`：波形不覆盖当前温度 → 改 Fixed temperature。

## 6. 拿到卖家的 .wbf 之后

按 `components/display_ed103tc2/waveforms/README.md` 转成 `epdiy_ED103TC2.h`，menuconfig 选 `Custom`，重新 build。
其余代码一行不用改。

## 7. 后续换自己的 PCB 时

- 复制 `components/board_seller_v7` 为 `components/board_xxx_v1`，只改引脚宏、电源控制和 I2C 部分；
- 若新板保留 TPS65185 I2C（强烈建议），直接沿用官方 `epd_board_v7.c` 的思路：软件 VCOM + 温度读取 + PG 检测；
- `main.c` 里只需把 `&epd_board_seller_v7` 换成新板对象。
