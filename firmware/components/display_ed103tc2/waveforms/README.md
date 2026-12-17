# ED103TC2 自定义波形

仅在确认来源、屏批次、授权、温区、帧频和各模式含义后接入。卖家板借用的 ED097TC2 单温区表仅供点亮，不能用于判断全温效果。P18D 的板级电源和温感接口须另做适配。

采用 EPDiy 文档所指的 [vroland/inkwave 改版](https://github.com/vroland/inkwave/blob/master/main.c)。该版 -f 指定输入格式，-o 写出 JSON。不要使用原版的 WRF 输出，或把 IT8951 固件当作 WBF。下列命令只在临时目录中处理已核对的输入，EPDIY 指向库根目录。

~~~sh
inkwave -f wbf -o panel.json panel.wbf
python3 "$EPDIY/scripts/waveform_hdrgen.py" --list-modes epdiy_ED103TC2 < panel.json
python3 "$EPDIY/scripts/waveform_hdrgen.py" epdiy_ED103TC2 < panel.json > epdiy_ED103TC2.h
~~~

先核原始 JSON，尤其是负温区的有符号编码、温区端点、模式与相位时间，不要假设不同面板模式号相同。整数温度按上下界匹配，共用端点归后一区间，空洞和越界拒刷。LCD 路径需要实测恒定帧周期，不能假定逐相位可变时长生效。

把验证合格的头文件放在该目录，选择 ED103TC2_WAVEFORM_CUSTOM 重新构建。VCOM 按每片屏单独校准。当前仓库未提供 ED103TC2 量产波形。
