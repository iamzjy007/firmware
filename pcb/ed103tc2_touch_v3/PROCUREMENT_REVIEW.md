# V1 历史采购审查（已被V2交接单取代）

本文保留历史记录；本目录当前版本请使用FACTORY_HANDOFF.md、FACTORY_BOM_SPEC.md与更新后的PROCUREMENT_CANDIDATES.csv。本文旧J5/U6选型不适用于V2。

本文件适用于 5～20 套工程样机。`PROCUREMENT_CANDIDATES.csv` 按每个装配位号列出候选料；其中 `EXACT_MPN` 表示已找到与原设计型号相同的目录项，`CATALOGUE_MATCH` 只表示目录参数初步符合，均不代表嘉立创已接受该封装、旋转角度或实时报价。旧 BOM 的 `Inherited_LCSC_NOT_REVERIFIED` 不能当成已审核的下单料号。

## 板尺寸及电池方案

- 主板约 100 × 75 mm；新版触摸板 **98 × 36 mm**，五个 14 mm 电极中心位于 x=11、30、49、68、87 mm。两块板可分别按 100 × 100 mm 以内的常规尺寸询价；它们是**两个不同的 PCB 订单**，且主板四层、触摸板两层。请让工厂按最终 Gerber 确认尺寸及收费档，不能按源文件名称报价。
- 首批推荐**单节 3.7 V、903450、约 2000 mAh、带保护板**的聚合物锂电池。该尺寸类别约 9 × 34 × 50 mm；国内供应商有现货目录，端子常见 XH 2.54，但其默认版本可能标“反向端子”。这些商品描述**不保证**任何品牌的针脚极性一致。选定整机外壳后再决定电池固定区和线长。
- 主板 J5 保留原 2.54 mm 双孔：**1=GND，2=BAT+**。首版指定 [Molex 22232021 / C234180](https://item.szlcsc.com/233950.html) 极化摩擦锁板端针座；配 [Molex 22012021](https://www.molex.com/en-us/products/part-detail/22012021) 两针线端壳及相容 KK 压接端子。该针座的针距与现有两孔相同，但塑壳比原裸排针大，工厂在手插前须核对板边、邻件及外壳净空；现有通用 J5 封装未完整表达塑壳外形。装电池前以万用表实测电池、线束、PCB 三处极性，不可仅凭线色判断。
- 此改法保留 2.54 mm 焊孔，不等同 JST PH 2.0 或 JST XH 2.5；这些插座不能直接塞入现有 J5。Molex 22232021 为 THT，需厂商确认手插/手焊报价及提供配套线束；若工厂不能保证塑壳净空或原装料，先不要把电池接口视为量产签核通过。
- R9=6.8 kΩ，TP4056 的标称充电电流约 180 mA。2000 mAh 电池理想恒流时间已超过 11 h，实际充满会更长。确认电池保护板、最大充电电流、放电电流与供应商规格；首次测充电温升、边充边用和低电压关机。主板没有电量计或完整的电池保护电路，保护必须由电池包提供。

电池参考：[德朗能 903450 2000mAh 目录](https://www.dlgbattery.com/wlzn)。该目录展示尺寸与默认端子，是否带保护板及线序必须按具体采购 SKU 与卖家确认。JST 连接器规格参考 [PH 2.0 数据表](https://www.jst-mfg.com/product/pdf/eng/ePH.pdf) 和 [XH 2.5 数据表](https://www.jst-mfg.com/product/pdf/eng/eXH.pdf?5e4e637059030=)。

## 核心料与缺料应对

| 位号 | 首批候选 | 缺料时的处理 |
|---|---|---|
| U3 | [TI TPS651851RSLR / C702311](https://www.lcsc.com/product-detail/C702311.html) | 保留原型号；不要把其它 TPS65185x 型号直接当引脚与电源能力等效。若缺料，优先跨渠道采购原型号，之后再重新设计高压区。 |
| U8 | [ESP32-S3-WROOM-1-N16R8 / C2913202](https://lcsc.com/product-detail/WiFi-Modules_Espressif-Systems-ESP32-S3-WROOM-1-N16R8_C2913202.html) | 同型号跨渠道；不同 flash/PSRAM 规格须核对固件配置、封装和射频区。 |
| U6 | [Hirose FH12-40S-0.5SH(55) / C202114](https://lcsc.com/product-detail/FFC-FPC-Connectors_HRS-Hirose-FH12-40S-0-5SH-55_C202114.html) | 无已批准平替。40 针、0.5 mm、上下触点、1 脚和排线厚度都需对图与实物确认；替换插座要改封装并重新验证屏幕排线方向。 |
| 触摸 U1 | [Microchip CAP1206-1-SL-TR / C2652106](https://www.lcsc.com/product-detail/touch-sensors_microchip-cap1206-1-sl-tr_C2652106.html) | 最近目录仅显示 27 片，先锁定首批所需数量。CAP1206-2 可能需更改 I²C 地址，换国产触摸芯片需要改原理图、布线和驱动；无已批准直接平替。 |
| U2 | [NXP PCA9535PW,118 / C255606](https://www.lcsc.com/product-detail/C255606.html) | [UMW PCA9535PW / C42420616](https://www.lcsc.com/product-detail/C42420616.html) 仅是候选，先逐脚核对封装、电压、复位、INT 与上电状态，再实机验证。 |
| U7 | [NXP PCF8563T/5,518 / C7440](https://www.lcsc.com/product-detail/C7440.html) | 同型号跨渠道优先；国产 PCF8563 兼容型号需确认晶振驱动、报警/中断和待机电流。 |
| U9 | [WCH CH340C / C84681](https://www.lcsc.com/product-detail/C84681.html) | 同型号跨渠道优先；更换串口桥需核对封装、时钟与下载电路。 |
| U11 | [TP4056-42-ESOP8 / C16581](https://www.lcsc.com/category/1005.html?globalKeyword=TP4056&s_z=n_q_TP4056&scene=FULL_MATCH) | 只能选带合适裸露焊盘、4.2 V 锂电充电版本，核对 9 脚散热地焊盘。 |
| J9 | [Hirose DM3D-SF / C719027](https://lcsc.com/product-detail/SD-Card-Connectors_HRS-Hirose-DM3D-SF_C719027.html) | 同尺寸微型 TF 卡槽须对焊盘、定位柱、卡插方向和外壳开口，不允许仅按“microSD”替换。 |

## 已补候选的被改电源料

| 位号 | 候选 | 审查点 |
|---|---|---|
| C20、C25 | [CCTC 10 nF / 50 V / X7R / 0805，C48543588](https://www.lcsc.com/product-detail/C48543588.html) | 与 0805 焊盘和实际耐压核对。 |
| C27、C33 | [三星 2.2 µF / 50 V / X7R / 0805，C2762602](https://www.lcsc.com/product-detail/C2762602.html) | 需用厂商直流偏压曲线核对工作电压下的**有效容量**，仅标称 2.2 µF 不够。 |
| C29、C30 | [Yageo 100 nF / 50 V / X7R / 0805，C277502](https://www.lcsc.com/product-detail/C277502.html) | 工作电压与封装。 |
| R21 | [FOJAN 680 kΩ / 1% / 0603，C2907061](https://www.lcsc.com/product-detail/Chip-Resistor-Surface-Mount_FOJAN-FRC0603F6803TS_C2907061.html) | 电阻额定工作电压至少覆盖该支路；不要改阻值。 |
| R22 | [Yageo 150 kΩ / 1% / 0603，C114660](https://www.lcsc.com/product-detail/Chip-Resistor-Surface-Mount_150KR-1503-1_C114660.html) | 阻值和精度。 |
| R24 | [KOA 37.0 kΩ / 1% / 0603，C4013510](https://www.lcsc.com/product-detail/C4013510.html) | **VGH 反馈关键阻值**，不可用 36 kΩ 或 39 kΩ 随意代替。 |
| C44 | [Murata 10 µF / 10 V / X7R / 0805，C86038](https://www.lcsc.com/product-detail/C86038.html) | 核对工作电压下的有效容量。 |
| R34～R36 | [厚声 47 kΩ / 1% / 0603，C25819](https://www.lcsc.com/product-detail/C25819.html) | 可与原 R26～R29 候选归并采购，仍须查实时库存。 |
| 触摸 R1～R3 | [厚声 4.7 kΩ / 1% / 0603，C23162](https://www.lcsc.com/product-detail/Chip-Resistor-Surface-Mount-UniOhm_4-7KR-4701-1_C23162.html) | 同料合并。 |

触摸板 C1/C2 等仍需按详细尺寸、额定电压和实时库存落定。剩余大量继承的电阻电容料号也尚未逐一对照厂商数据表；CSV 将它们标为 `INHERITED_RECHECK`。尤其 L1/L2 要核对**饱和电流、DCR、尺寸与高度**，不是只看电感量。工厂缺料清单到手后，按 `PROCUREMENT_CANDIDATES.csv` 每一行回填选中的最终型号、链接和报价，再生成最终投产 BOM；此表不应直接导入一键 PCBA 下单。

## 仍需实物确认的风险

1. **ED103TC2 物理连接**：目前照片不足以证明触点面、排线厚度和第 1 脚与 U6 完全一致。采购 U6 前将实物排线或卖家尺寸图与 Hirose 图纸对照；首次接屏断电检查。
2. **高压能力**：参考规格 VGL 最坏电流约 28.78 mA，TPS651851 VEE 能力约 15 mA。首板先测高压输出、负载、纹波、温升和连续刷新；DRC 通过不证明可稳定点亮此屏。
3. **电池机械/保护**：留出 9 × 34 × 50 mm 电池外包、保护板、导线与膨胀空间；不得压在触摸电极背面。单节保护板的过充、过放、短路门限要有卖家资料。
4. **触摸实际面板**：缩至 19 mm 中心距后，需在最终绝缘盖板、金属框和握持状态下调灵敏度并检查邻键串扰；98 mm 板宽给工厂预留不到 2 mm 的 100 mm 档余量，若需邮票孔/工艺边会改变收费档。
5. **贴装工艺**：U3 QFN、U11 裸露焊盘、U6 FPC、J9 卡槽、ESP32 模组禁布区及 J8/J1 线束方向都需要工厂按数据表复核封装及坐标文件的旋转角。收到第一套后先低压空载测试，再逐项加屏和电池。

每次下单前需重新查库存/价格，因为目录数量持续变化；本次查到 CAP1206-1 数量偏低。当前文件是**工程样机采购建议**，不是已完成的全部 BOM 与替代料签核。
