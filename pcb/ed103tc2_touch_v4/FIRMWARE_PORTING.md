> V4接口位置与装配限制以README.md为准。本文历史坐标已被V4替代，电气功能说明继续适用。

# 新板固件接口

## V3 物理电源补充

SW3 OFF会切断主系统电源，插USB仍可充电并枚举CH340，但不能下载到已关机MCU；下载和串口日志需先拨ON。HOME触摸仅在SW3 ON时用于软件休眠/唤醒，不能唤醒物理OFF。切OFF前先结束TF写入/固件升级；完整阅读器应及时保存阅读进度，避免把长期打开文件留到硬断电时。

PCF8563改为独立RTC_AON保持供电，切OFF/ON不应重新初始化丢弃有效时间。启动时先检查VL/时间有效性，再决定是否校时；无需要时关闭CLKOUT并清理未使用报警，验证OFF期间时钟保持。Q2隔离电池分压，GPIO1及5.533333倍率不变；启动后等待RC稳定再采样并实测校准。CAP1206地址仍为0x28，初始化第三参数仍是阈值。

这份说明针对新板，不能套用于已购买的卖家板。原来的 `firmware/` 未被改写。

## 必须变更的定义

| 项目 | 新板 |
|---|---|
| EPD 板级定义 | 官方 `epd_board_v7`，不是 `epd_board_seller_v7`、不是 8 位 `epd_board_v7_raw` |
| 屏定义 | 已有 `ED103TC2`，1872×1404、16 位；波形/镜像仍需实测 |
| I²C | SDA39、SCL40；同一个 master bus handle |
| PCA9535 | 0x20；软件用 PCA9555 驱动的寄存器接口 |
| TPS651851 | 0x68；只有 WAKEUP 拉高后才接受通信 |
| CAP1206-1 | 0x28；IRQ=GPIO20，低有效 |
| TF MISO/DAT0 | GPIO3 |
| TF MOSI/CMD | GPIO19 |
| TF CLK | GPIO46 |
| TF CS/DAT3 | GPIO0；保留启动上拉，首板先跑 10 MHz |
| 电池 ADC | GPIO1 / ADC1_CH0 |
| 电池分压倍率 | (680k+150k)/150k = **5.533333**，不是旧软件的 ×2 |
| UART0 | TX43、RX44，CH340 |
| 原生 USB | 关闭，GPIO19/20 已分配给其它外设 |
| GPIO35/36/37 | N16R8 内部 PSRAM 占用，禁止使用 |

GPIO0、3、45、46 是启动相关引脚。上电时 SD 卡 CS 必须保持高；CLK46 保持低，卡不应在复位时驱动启动相关网络。GPIO3 的外部电平还可能影响 JTAG 选择。需覆盖“插卡启动、未插卡启动、下载模式、深睡唤醒”的实测，禁止固件为省事改变 eFuse。

## EPD 与触摸共享 I²C

本工程参考官方 EPDiy 2.1.3 的 `EpdInitConfig`。先创建一份 I²C master 总线，CAP1206 和 EPDiy 使用同一 handle。不要创建两套同引脚总线，也不要同时混用 legacy `i2c_driver_install` 与新 master 驱动。

```c
EpdI2cConfig i2c_config = {.bus_handle = bus};
EpdInitConfig init_config = {.i2c = &i2c_config};
epd_init_with_config(&epd_board_v7, &ED103TC2, EPD_LUT_1K, &init_config);
epd_set_vcom(panel_label_vcom_mv); // 正整数 mV；具体值按该片屏标签
const uint8_t touch_threshold = 0x20; // 触摸阈值示例，不是 I²C 地址；实物调参
cap1206_init(&cap, bus, touch_threshold); // 本工程驱动内部使用 CAP1206-1 地址 0x28
```

本工程函数签名为 `cap1206_init(cap1206_t *, i2c_master_bus_handle_t, uint8_t threshold)`，第三个参数是阈值。CAP1206-1 的 7 位 I²C 地址 `0x28` 在 `firmware_bringup/components/cap1206/cap1206.c` 的 `device_address` 中指定；不要为了改地址而把阈值参数改成 `0x28`。PCA9535 则使用另一个地址 `0x20`。

释放外部 bus 之前，先结束 EPDiy 和 CAP 的 device handle 使用。GPIO38 仍然是官方 PCA 中断；GPIO20 为触摸中断，两者不是同一根线。

保留官方电源上/下电顺序和 PG 检测。旧应用中所有 `board_seller_v7_force_poweroff()` 及其直接操作 GPIO46 的路径都需要替换为新板的 EPD 电源接口。不能只替换一处 `epd_init()` 然后继续沿用旧的强制关电实现。

## 五键接入阅读器

把原 `buttons_adc` 输入层替换为事件输入后端；应用枚举增加 BACK、HOME，保留 PREV/NEXT/OK 的原有语义映射。不要通过模拟 ADC 数值把五键硬塞进三键判断。

默认硬件/软件参数起点：CAP 活动输入 0x3E、噪声过滤默认开启、多指拒绝；软件 20 ms 轮询、40 ms 稳定判定。读取触摸状态前清除 INT 的锁存；噪声或多指应取消动作并等待全释放。实际阈值按最终面板、温度与刷新干扰测试调整。

休眠前先停止 EPD 刷新并执行正常下电，清理 SD 文件操作，CAP 切入仅 CS6 的 Standby，等待所有键释放和 IRQ 恢复高，再启用 GPIO20 低电平唤醒。唤醒后先丢弃唤醒手势直到释放，避免误翻页。`firmware_bringup` 有这一硬件链路的示例。

## 独立低压测试固件

进入 `firmware_bringup`，在 ESP-IDF 5.3+ 的命令窗口执行 `idf.py -DIDF_TARGET=esp32s3 build`，通过 CH340 端口运行 `idf.py -p COMx flash monitor`。不要在原卖家板上使用该测试固件。

测试会先把 PCA 的 EPD 控制全部置低，然后检查 CAP 型号并做初始校准；TF 卡挂载失败不会格式化；电池只输出 ADC 原始值。按键通过串口报告 DOWN/SHORT/LONG，HOME 按住约 2 s 后释放进入深睡，再触摸 HOME 唤醒。此程序没有屏幕刷新、充电电量算法和正式阅读器 UI。
