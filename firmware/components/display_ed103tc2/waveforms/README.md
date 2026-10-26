# ED103TC2 自定义波形

拿到卖家/屏厂给的 `.wbf` 文件后，在这里生成 `epdiy_ED103TC2.h`，然后在
`idf.py menuconfig` → `ED103TC2 10.3-inch display` → `Waveform` 选 `Custom`。

## 生成步骤

1. 编译 [inkwave](https://github.com/fread-ink/inkwave)（Linux/WSL/macOS）：

   ```bash
   git clone https://github.com/fread-ink/inkwave && cd inkwave && make
   ```

2. 先看看 wbf 里有哪些模式（确认含 GC16 / GL16 / DU）：

   ```bash
   ./inkwave -f json ED103TC2.wbf | python3 ../../../../epdiy/scripts/waveform_hdrgen.py --list-modes epdiy_ED103TC2
   ```

3. 生成头文件（模式 0=INIT, 1=DU, 2=GC16, 5=GL16 已够用；温度范围按需要裁，越窄头文件越小）：

   ```bash
   ./inkwave -f json ED103TC2.wbf \
     | python3 ../../../../epdiy/scripts/waveform_hdrgen.py --export-modes 0,1,2,5 --temperature-range 0,50 epdiy_ED103TC2 \
     > epdiy_ED103TC2.h
   ```

   `waveform_hdrgen.py` 依赖同目录下的 `modenames.py`，请在 `epdiy/scripts/` 目录里执行或把两者一起复制。

4. 把 `epdiy_ED103TC2.h` 放在本目录，重新 `idf.py build`。

## 说明

- 头文件里定义的对象名必须是 `epdiy_ED103TC2`（`waveform_hdrgen.py` 的位置参数）。
- 自定义波形一般比借用的 ED097TC2 波形效果更好（灰阶更准、残影更少），但先用借用波形把屏点亮再说。
