#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 font_cn16 码表 + 补字表重裁微软雅黑子集（heiti_subset.otf）。"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
CN16 = ROOT.parent / "font_cn16" / "font_cn16_data.c"
OUT = ROOT / "heiti_subset.otf"
CPS = ROOT / "cps_rebuild.txt"
MSYH = Path(r"C:\Windows\Fonts\msyh.ttc")

# 点阵字库未收录、圣经/宗教/现代文本常见的字（码点显式写出，避免源文件编码问题）
EXTRA_CPS = [
    0x7942,  # 祂（神称「他」）
    0x7962,  # 祢（神称「你」）
    0x79A7,  # 禧
    0x7B75,  # 筵
    0x71D4,  # 燔
    0x5E55,  # 幕（多数字库有；保留无妨）
    0x5E5F,  # 幔
    0x5587,  # 喇
    0x560E,  # 噶
    0x8FE6,  # 迦
    0x5357,  # 南
    0x5DF4,  # 巴
    0x6BD4,  # 比
    0x4F26,  # 伦
    0x8036,  # 耶
    0x8DEF,  # 路
    0x6492,  # 撒
    0x51B7,  # 冷
    0x5F25,  # 弥
    0x8D5B,  # 赛
    0x4E9A,  # 亚
    0x4F2F,  # 伯
    0x62C9,  # 拉
    0x7F55,  # 罕
    0x4EE5,  # 以
    0x6492,  # 撒
    0x96C5,  # 雅
    0x5404,  # 各
    0x6469,  # 摩
    0x897F,  # 西
    0x4E9A,  # 亚
    0x4F26,  # 伦
    0x6CD5,  # 法
    0x5229,  # 利
    0x8D5B,  # 赛
    0x90FD,  # 都
    0x8BE5,  # 该
    # 常见标点 / 全角（部分点阵未单独收录）
    0x2014,  # —
    0x2026,  # …
    0x00B7,  # ·
    0x2022,  # •
    0x300A,  # 《
    0x300B,  # 》
    0x3008,  # 〈
    0x3009,  # 〉
    0x3010,  # 【
    0x3011,  # 】
]


def collect_cps() -> list[int]:
    cps: set[int] = set()
    if CN16.exists():
        text = CN16.read_text(encoding="utf-8", errors="ignore")
        for m in re.findall(r"0x([0-9A-Fa-f]{4,6})", text):
            cps.add(int(m, 16))
    for a, b in (
        (0x20, 0x7E),
        (0xA0, 0xFF),
        (0x2010, 0x2027),
        (0x3000, 0x303F),
        (0xFF00, 0xFF60),
    ):
        cps.update(range(a, b + 1))
    cps.update(EXTRA_CPS)
    return sorted(c for c in cps if c > 0)


def main() -> int:
    if not MSYH.exists():
        print("missing", MSYH, file=sys.stderr)
        return 1
    cps = collect_cps()
    CPS.write_text("\n".join(f"U+{c:04X}" for c in cps), encoding="ascii")
    print("codepoints", len(cps), "extra includes U+7942", 0x7942 in cps)
    cmd = [
        sys.executable,
        "-m",
        "fontTools.subset",
        str(MSYH),
        "--font-number=0",
        f"--unicodes-file={CPS}",
        f"--output-file={OUT}",
        "--no-hinting",
        "--layout-features=",
        "--glyph-names",
        "--notdef-glyph",
        "--notdef-outline",
        "--recommended-glyphs",
        "--name-IDs=*",
        "--drop-tables+=DSIG,GSUB,GPOS,GDEF,vhea,vmtx,MERG,meta",
    ]
    print(" ".join(cmd))
    subprocess.check_call(cmd)
    print("wrote", OUT, "bytes", OUT.stat().st_size)
    # verify
    from fontTools.ttLib import TTFont

    font = TTFont(str(OUT))
    cmap: dict[int, str] = {}
    for t in font["cmap"].tables:
        cmap.update(t.cmap)
    for cp in (0x7942, 0x7962, 0x4ED6, 0x795E):
        print(f"U+{cp:04X} ->", cmap.get(cp))
    CPS.unlink(missing_ok=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
