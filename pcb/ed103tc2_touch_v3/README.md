# ED103TC2 V3：侧置电源开关工程样机

2026-11-12。本版在V2上增加侧置SW3、电源负载开关、USB串口断电隔离、电池ADC隔离及RTC保持供电。当前交付依据为FACTORY_HANDOFF.md与POWER_SWITCH_V3.md。V2原目录保持不变；旧版资料在本目录的*_V2_ARCHIVE.md中，仅供追溯。

打开mainboard/ed103tc2-main-v1.kicad_pro与touchboard/ed103tc2-touch5-v1.kicad_pro。内部-v1文件名用于保持KiCad项目引用，实际版本以目录V3、板上V3.0及SHA256.json为准。主板四层，触摸板两层。V3触摸板与V2电气设计相同。

SW3 OFF时，MCU、屏电源、触摸与TF等主系统关闭，插USB可充电；CH340仍可被电脑识别，但MCU需SW3 ON后才能下载。RTC保持电路和充电/采样等支路仍有少量耗电，不是电池物理脱离，OFF电流需实测。不要在写TF、升级固件时直接拨断电。

工程包可供DFM和首件打样；尚未实机验证OFF电流、充电、RTC保持、点屏或最终外壳。RESET为维修针孔用途，BOOT为内部维护用途。机械开孔与按键帽应先做打印壳试装，不能直接据此开模。

## 文件

- FACTORY_HANDOFF.md：工厂交接、生产文件与首件门槛。
- POWER_SWITCH_V3.md：供电结构、ON/OFF验收与侧拨开关机械位置。
- FACTORY_BOM_SPEC.md、PROCUREMENT_CANDIDATES.csv：逐位号采购规格及明确候选。
- VALIDATION.json：ERC/DRC/一致性及电源连接审查结果。
- mainboard/和touchboard/：源文件、Gerber ZIP、BOM及坐标。
- FIRMWARE_PORTING.md：固件迁移要求。现附低压测试固件，不是完整点屏阅读器固件。

## 重建与导出

使用KiCad 9自带Python依次运行tools/finish_v3.py、tools/clean_v3_routes.py、tools/release.py。finish_v3从相邻V2或本包baseline_v2中的两个源文件构建本次增量；清理脚本只移除两个改线信号上的废弃悬空支路，不忽略DRC规则。手工编辑当前EDA后不要运行finish脚本覆盖编辑，应直接运行release.py检查导出。

导出后运行tools/procurement_audit.py、tools/factory_specs.py、tools/pack_factory.py更新采购表和工厂包。禁止把V1/V2生成脚本直接用于当前生产文件。
