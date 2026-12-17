# 墨水屏（E-Ink / EPD）TCON 与波形文件资料库 Top 10

围绕墨水屏的 **TCON（时序控制器 / 软硬实现）** 以及 **波形文件（Waveform / `.wbf` / `.wrf` / LUT）**，目前开源界、电子书逆向社区和硬件论坛已经积累了非常系统的资料。

本文档按照**资料完整度、工具链丰富程度、对 TCON 原理与波形格式的覆盖深度**由大到小，汇总出 Top 10 资料库与社区。

---

## 1. Modos-Labs / Glider & Caster（GitHub）

* **链接**：https://github.com/Modos-Labs/Glider
* **核心价值**：目前开源社区中关于 **E-Ink 原理、FPGA 硬件 TCON（Caster）与低延迟波形驱动** 最系统、文档最详尽的项目。
* **包含资料**：
  * 从零讲解 E-Ink 物理原理、Source/Gate Driver 时序、多电压驱动（±15V / ±10V / ±6V）以及波形 LUT（查找表）机制。
  * 完整开源了 FPGA 硬件 TCON 设计（Caster）和 PCB（Glider），支持并行接口墨水屏（E Ink、OED、DES）以及 Kaleido 彩屏，实现 `<20μs` 处理延迟。
  * 附带无 Datasheet 屏幕的逆向适配指南（Using Screens without Datasheet）与兼容屏幕清单。

## 2. vroland / epdiy（GitHub & ReadTheDocs）

* **链接**：https://github.com/vroland/epdiy
* **核心价值**：基于 ESP32 / ESP32-S3 的 **软件 TCON（Software TCON）** 标杆项目，生态最活跃，适合直接上手驱动拆机并口墨水屏。
* **包含资料**：
  * Wiki 中专门的《Waveform timings for epdiy》文档，详述了 16-slot 波形阶段编码、CKV 时序以及与原厂波形的差异。
  * 提供内置波形（`EPD_BUILTIN_WAVEFORM`）、灰阶刷新模式（`MODE_GC16` / `MODE_GL16`）以及从原厂 `.wbf` 文件解析/转换波形的脚本思路。

## 3. fread-ink / inkwave（GitHub）

* **链接**：https://github.com/fread-ink/inkwave
* **核心价值**：专门针对 E Ink 原厂 **`.wbf` 转 `.wrf`（NXP/Freescale i.MX EPDC 格式）** 的开源逆向工具。
* **包含资料**：
  * 完整解析了 Kindle 等设备排线 Flash 中存储的 `.wbf` 波形文件结构与元数据（如校验和算法、模式指针偏移、温度分段等）。
  * 可直接阅读 C 源码来理解工业级 EPDC 驱动（i.MX 508 及后续系列）如何加载和调用波形表。

## 4. bootdsc / Fastwave-Eink-Driver（GitHub）

* **链接**：https://github.com/bootdsc/Fastwave-Eink-Driver
* **核心价值**：专注于 **SPI 墨水屏（SSD1683 / SSD1677 / SSD1681）自定义高速波形 LUT** 的实测型资料库。
* **包含资料**：
  * 拆解了控制器寄存器（如 `0x22`、`fr` 帧率、驱动电压 ±17V）对刷新时间和对比度的真实影响，将原厂 336–540ms 局刷压到 24–89ms。
  * 包含防烧屏（Burn-in）恢复序列文档（`BURN-IN.md`）与视频流/实时刷新工具（`ink_flow.py`）。

## 5. MobileRead Forums — E-Ink Developer / Kindle Hacking 板块

* **链接**：https://www.mobileread.com/forums/ （经典长贴示例：`showthread.php?t=218927`）
* **核心价值**：历史最久远的**电子书硬件与 `.wbf` 波形文件交流阵地**，沉淀了大量 Kindle / Kobo / Nook 拆机屏的实测数据。
* **包含资料**：
  * Kindle 系统中 `/opt/eink/images/*.wbf` 与排线 EEPROM（含 Panel ID、VCOM 电压）的对应关系及提取/刷写方法。
  * 换屏后出现残影、对比度异常、波形不匹配的排错经验。

## 6. Reddit — r/eink 社区

* **链接**：https://www.reddit.com/r/eink/
* **核心价值**：当前最新**彩色墨水屏（Spectra 6 / BWRY / Kaleido）波形逆向**与极客讨论最集中的地方。
* **包含资料**：
  * 包含大量开发者分享的最新彩色墨水屏 LUT 逆向成果（例如将 BWRY 刷新压到 0.13s、Spectra 6 局刷的实测波形表与工具）。

## 7. Essential Scrap — E-Ink Waveforms（早期经典博客）

* **链接**：http://essentialscrap.com/eink/waveforms.html
* **核心价值**：被 Glider 等众多开源项目引用的**早期 E-Ink 波形逆向启蒙文档**。
* **包含资料**：
  * 以极简的方式讲透了无控制器并口屏如何用单片机（MCU）通过 GPIO 模拟 TCON 时序、如何用 2-bit 编码（`00` VCOM / `01` -15V / `10` +15V / `11` Hi-Z）驱动像素点变黑变白。

## 8. NekoCal（开源软件 TCON 历史项目）

* **核心价值**：早期支持灰阶显示的 **MCU 软件 TCON** 开源参考方案（已停止更新，但仍被广泛作为代码参考）。
* **包含资料**：
  * 展示了在资源受限的微控制器上如何实现双帧缓冲（Framebuffers）状态比对与灰阶 LUT 查表驱动。

## 9. Soldered Electronics — Inkplate 系列开源库

* **链接**：https://github.com/SolderedElectronics/Inkplate-Arduino-library
* **核心价值**：基于 ESP32 和 `epdiy` 思路演进的商业化开源硬件生态，适合快速参考多尺寸拆机屏的**现成驱动参数与 VCOM/时序配置**。

## 10. Waveshare（微雪电子）官方 Wiki & FAQ

* **链接**：https://docs.waveshare.com/
* **核心价值**：虽然是商业模块文档，但其 FAQ 与示例代码库对 **SPI 控制器（UC/SSD 系列）波形加载流程、温度补偿表、`.wbf` 批次对应关系** 做了最直观的入门说明，适合查寄存器手册时对照阅读。

---

## 建议查阅路线

* **从头理解 TCON 架构与并口屏波形**：`Glider` → `epdiy Wiki` → `Essential Scrap`
* **逆向电子书原厂 `.wbf` / 刷写排线 EEPROM**：`inkwave` + `MobileRead 论坛`
* **玩 SPI 屏（含黑白与 BWRY/Spectra 6 彩屏）自定义快刷波形**：`Fastwave-Eink-Driver` + `Reddit r/eink`