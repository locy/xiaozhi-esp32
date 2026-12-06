#!/usr/bin/env python3
"""產生 main/display/s2t_table.h：簡體→繁體（台灣用字）單字對照表，給對話文字顯示前轉換用。

只收「繁體字在內建字型 charset 裡」的字；字型沒有的保留簡體（server 會送該字點陣）。
需要 opencc-python-reimplemented：pip install opencc-python-reimplemented
用法：python scripts/gen_s2t_table.py
"""
import json
import os
import tempfile
from pathlib import Path

from opencc import OpenCC

ROOT = Path(__file__).resolve().parent.parent
# 專案內含繁體的字型（scripts/build_tw_font.py 產生）
CHARSET = ROOT / "components" / "xiaozhi-fonts" / "charsets" / "common.json"
OUT = ROOT / "main" / "display" / "s2t_table.h"


def main() -> None:
    font = {chr(c) for c in json.loads(CHARSET.read_text(encoding="utf-8"))["codepoints"]}
    st = Path(__import__("opencc").__file__).parent / "dictionary" / "STCharacters.txt"
    cc = OpenCC("s2tw")  # 單字取第一候選 + 台灣異體（裏→裡 等）
    pairs = []
    for line in st.read_text(encoding="utf-8").splitlines():
        s = line.split("\t")[0]
        if len(s) != 1:
            continue
        t = cc.convert(s)
        if len(t) == 1 and t != s and t in font and ord(s) < 0x10000 and ord(t) < 0x10000:
            pairs.append((ord(s), ord(t)))
    pairs.sort()
    body = ",\n".join(f"    {{0x{s:04X}, 0x{t:04X}}}" for s, t in pairs)
    text = (
        "// 由 scripts/gen_s2t_table.py 產生，勿手改。\n"
        "#pragma once\n#include <cstdint>\n\n"
        f"// {len(pairs)} 組：簡體 → 繁體（台灣），依簡體碼位排序供二分搜尋\n"
        f"static const uint16_t kS2TTable[][2] = {{\n{body}\n}};\n"
    )
    fd, tmp = tempfile.mkstemp(dir=OUT.parent, suffix=".tmp")
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        f.write(text)
    os.replace(tmp, OUT)
    print(f"{OUT}: {len(pairs)} pairs")


if __name__ == "__main__":
    main()
