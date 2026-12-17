# P18D1 普通款工程复核

在本目录使用 Python 3.13。无串口操作，无充电、PMIC 或 GPIO 写入。生成物在 [首件准备](../../pcb/P18D/首件准备/README.md)。先把空表另存到工程以外再填数据，audit.py 会重新生成清单和询价空表。以下命令使用独立环境内的 sexpdata、numpy、mapbox-earcut 2.1.0 和 cadquery-ocp-novtk 7.9.3.1.1。

~~~powershell
python -B audit.py
python -B test_tools.py
python -B gauge.py D:/CodexProjects/P18D1_EVT_20261217/fit
python -B fit.py D:/CodexProjects/P18D1_EVT_20261217/fit
~~~

- audit.py 核验四份外部哈希、P18D1 内部清单、KiCad 板文件与 XML 网表中非空焊盘号的网络、四种 BOM 的坐标和型号、已归档 ERC/DRC 结果。没有重新运行 KiCad。输出的 pins.h 是逻辑网络映射，不指定 LCD 硬件字序。XLE、XSTL、MODE、XOE 需另做时序设计。
- board_input.h 在外部已提供有效采样的前提下，按约 5 ms 采样、连续 3 次确认、稳定释放后重新接收单键。高有效为待测假设。bank_valid 只能在键组供电与通信均可靠时置位。p18_observe_e 对隔离版的部分可疑电平进行锁存，不授权任何操作，不能代替硬件保护。ce_n 来自外部 TP591 测量，高低不确定时必须令 valid 为 0。test_inputs.c 可编译为无运行库的测试 DLL，check_inputs 返回 0 表示主机断言通过。它尚未接入正式固件。
- scope.py 接受填好的 CSV 副本。填入最小、最大、绝对不确定度及原始波形编号，计数项不确定度为 0。时钟周期比例按同次捕获局部周期计算。缺项、重复、单位或限值改动、范围越界、非数值返回非零。只能筛查摘要，原始证据、边沿对应关系、完整电压范围与放电过程须另审。
- quote.py 接受另存的询价 CSV，要求与原模板前 9 列匹配。金额为人民币单价，日期为 YYYY-MM-DD。缺项不估总价。test_tools.py 仅用合成输入测工具。
- fit.py 读取 P18D 旧总装与新旧主板，先验证原来 787 个实体的位置，再换入 D1 S 实体。保持 21 个根对象的顺序，重新导出可能不保留名称和颜色。输出的是几何参考，原板框、面板包络和线束中心线沿用原总装。gauge.py 根据 KiCad 的 Edge.Cuts 和 H1–H4 生成闭合 STL，只含板框和四孔。两者均不得用于电气生产。
