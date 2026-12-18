# 栖页 P18D1R2 跨机交接

**2026-12-18 先读 [普通版研发总档](doc/普通版研发总档.md#p18d1r2-首件交接) 与 [R2 设计和验证](pcb/P18D1/R2/README.md)。** 下一步是 [E 版厂家会审](pcb/P18D1/R2/P18D1R2_E_厂家会审.zip) 及无电试装，未下单。4.35 V 保持锁定。卖家 V7 无屏试验已完成，以下仅作历史与后续带屏准备，勿重复刷机。

**2026-12-17 续研进度**　卖家 V7 已做整片备份、RAM 无屏实测和测后比对。[V6 实测](tools/seller_v7_diag/CADENCE.md) 为 4096 相位、84.567 Hz。[T7–T12 补测](tools/seller_v7_diag/SIGNALS.md) 已完成。T12 动态换图及分时读取 4212 相位、84.485 Hz，测后整片 CHECK_OK。D1 的 MODE、XOE 和数据建立保持仍须在隔离负载上量测。无需重复首轮或写回。D1 尚未打板，先看 [首件准备](pcb/P18D/首件准备/README.md) 和研发总档末尾。以下为原始交接基准。

**换电脑后准备卖家 V7 带屏验证**　先读 [本次实验与限制](tools/seller_v7_diag/SIGNALS.md) 和总档末尾。可离线运行 `python -B tools/seller_v7_diag/verify_signals.py`，T10 保留历史失败，T11、T12 已复测。仓库只含脱敏记录和诊断源码，原机 16 MiB 备份及验证索引留在实测电脑。若后续需要写入，先在目标电脑核实同一设备的可恢复备份与整片比对，另行确认写入范围。不要沿用旧 COM 号。

**当前没有已验证的优化波形带屏镜像。** 严禁把无屏诊断程序接屏运行。先核对屏标签、TFT、VCOM、温区、波形匹配及供电关断条件，再单独准备卖家板显示固件和同图对照测试。带屏操作前通知用户，待确认再进行。

## 首轮任务与原机历史

用户要配合测试之前买的卖家 EPDiy V7 ESP32-S3 N16R8 开发板。请用中文协作，先读本文件和 [卖家板实测卡](tools/seller_v7/先读我.md)。本轮只计划备份、RAM 运行、采集结果、比对及断电恢复。先做软件自检和串口枚举。在用户确认实物已按下文拆好并明确开始测试后才操作串口。不要自行进行持久刷写、擦除、改 eFuse、烧录旧台架包或接屏。出现失败先保存日志和诊断。不要要求用户重复交代项目背景。

截至 2026-12-17，原电脑没有接入板子，仅看到 COM1，历史 CH340K 记录为 COM3，不能照搬端口。**从未实机备份、刷写或验证**。卖家板 RAM 与 Flash 专用镜像都已编译，25 项离线模拟通过。无屏内部测试通过也不等于真屏能用。

## 同步仓库

当前仓库是 https://github.com/iamzjy007/firmware.git 的 main，应用在子目录 firmware。库是 https://github.com/iamzjy007/epdiy.git 的 main，所需提交 ff59401c042483d6c1de000548b652ac0a4f568f。两个仓库平级。上游 vroland/epdiy 没有栖页改动。另一台电脑已有仓库时先检查 git status -sb 和 git remote -v，保留本地改动，不强制重置。确认分支为 main、远端正确后从各自目录执行 git pull --ff-only。若库的 origin 是第三方上游，可保留 origin，在库目录执行以下命令。已有 qiye 时先核对 URL 并略去第一行。

~~~powershell
git remote add qiye https://github.com/iamzjy007/epdiy.git
git fetch qiye main
git merge --ff-only qiye/main
git branch --set-upstream-to=qiye/main main
~~~

若两个仓库都没有，在选定的 D 盘父目录执行以下命令。

~~~powershell
git clone https://github.com/iamzjy007/firmware.git firmware
git clone https://github.com/iamzjy007/epdiy.git epdiy
~~~

## 第一轮实测流程

工具已放在 firmware **仓库根目录**的 tools/seller_v7。直接使用预编译 RAM 镜像无需 ESP-IDF、FreeType、WBF 或另一个仓库的构建产物。要求 Windows、D 盘可写，Python 3.11、esptool 4.12.0 和 pyserial 3.5。先执行以下两条命令，缺环境则在该目录运行 .\setup.cmd，它会用 py -3.11 建 D 盘虚拟环境。已有匹配 Python 可设置当前进程的 V7PY 指向 python.exe。若没有 D 盘，先和用户核实保存路径，工具内有 D 盘目录约定，不要静默写 C 盘。

~~~powershell
Set-Location .\tools\seller_v7
.\V7.cmd selftest
.\V7.cmd ports
~~~

1. 请用户在原机刷新结束、关机、拔 USB、断开锂电池、屏电源放电后，从主板端取下屏线与转接线，取出 TF 卡。绝缘台面，只接 CH340 USB 数据口。卖家示例 GPIO46 高开低关，板型不明先核实。专用应用启动后主动拉低并读回 GPIO46，ROM 和复位阶段无法保证电源状态。高压灯持续亮或发热需断电。
2. 比较接入前后 ports，确认新 CH340/CH340K 串口并关闭其他串口工具。用实际端口替换下方 COMx。一次只执行一条，非零退出或没有成功标记就停。每次串口操作可能触发复位。自动下载失败时按实测卡手动进入 ROM 并加 --manual，不能把阅读键当 BOOT。
3. inspect 应返回 INSPECT_OK。backup 保持供电，等 BACKUP_OK。确认原始文件 16,777,216 字节、整片设备 MD5 一致及本地 SHA-256 已核对。若旧程序启动改动 NVS，先保留首次备份。安全启动、Flash 加密、型号不匹配不绕过。
4. ram 用 ROM load_ram 加载至片内 RAM，串口 115200，不写 Flash，不必另开监视器。等候约 100 秒。完成后 check 再比对整片，CHECK_OK 后拔 USB。RAM 退出靠断电或复位，无需 restore。若无法校验或有异常，保持屏断开，先诊断。完全断电并确认残压消失后再按原方向接回屏线和 TF 卡，最后恢复供电验证原阅读程序。
5. 若要改走持久 Flash，先单独取得用户授权，并逐项遵守实测卡。若已有 pending.json，优先核对芯片身份和原备份，严禁覆盖。不要把 images/V7_RAM.bin 写入 Flash，也不要从旧 ZIP 中抽取同名镜像。

~~~powershell
.\V7.cmd inspect COMx
.\V7.cmd backup COMx
.\V7.cmd ram COMx
.\V7.cmd check COMx
~~~

备份和串口日志位于 D:\CodexProjects\栖页_卖家板实测\芯片MAC\时间编号。备份可能含 Wi-Fi 凭据，只保留在用户本机，不提交或上传。回报测试时只需 QY 行、错误摘要和校验结论。

## 判读及后续决策

- 目标 240 MHz CPU、80 MHz 八线 PSRAM、16 位 LCD_CAM、32 行双缓冲。800 + 604 有效行，44 块、176 描述符、659880 B，最后 28 行。805 + 616 个 CKV。两段重新启动导致 CKV 低电平额外间隙，必须实测，不允许伪报为无缝。
- 预期 phases=1024、internal_test=OK、physical_timing=NOT_TESTED。peak_refill_ticks 除 240 得 µs，建议 ≤45120 周期；最慢有效 MB/s 约为 15040×240 / peak_refill_ticks。phase_max_ticks 除 240000 得 ms，observed_rearm_ticks 除 240 得 µs。单独记录 PASS_INTERNAL、MARGIN_LOW 或失败。RAM 取指与从 Flash 取指有差异。测试结果不能证明屏座波形、实际行同步、供电和残影。
- 首轮通过后再安排隔离板级验证，重点第 800/801 行、XCL/XSTL 相位、D9–D15 建立保持和弹性负载。目标平均 33.333 MHz、约 85 相位/秒。保守短半周期筛查仍有约 0.5 ns 缺口。22 ℃ 热会话约 381 ms 正文和 165 ms 目录是模拟预算，非实测。
- 普通款以读经、低成本和屏安全优先。暂缓独立 TCON。P18D1 四层、原主控、202×244 mm、七键，K6 唤醒，低电约 15% 提醒且不强刷，4.35 V 继续锁住。S 普通款不装音频，V 选装 G18B、M20A 与 2014 喇叭。音频与屏共享数据线，不并发。
- 最新 [板档索引](pcb/P18D/README.md) 以 P18D1 为准，P18D 作为机械与伴音基准。主工程及四种装配 ERC/DRC 清零，未量产放行。卖家程序不得刷到 P18D1。固件已修复多温区、失败缓存与镜像裁剪，新增二值缓存、目录合并与独立无屏入口。正式阅读默认仍为旧板 11 MHz、借用 ED097TC2、固定 22 ℃，不能当成新品温控基准。
- 曾在 PineNote 固件中找到 ED103TC2U2 R373 研究样本，8 模式、14 温区。未确认匹配用户两片真屏及分发授权。原始 WBF 和生成 LUT 均不入库。见 [调研](pcb/P18D/P18D_ED103TC2_驱动复核/核验报告.md)。若要重编应用，另需 ESP-IDF 5.3.5 和同级 diy-esp32s3-epub-reader/externals/freetype-2.14.1。独立无屏测试不依赖这些源码。卖家专用入口是 tools/seller_v7/source/scan_seller.c，旧 main/scan_dry.c 是独立裸板程序，没有 GPIO46 关屏逻辑。
