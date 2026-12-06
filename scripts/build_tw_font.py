#!/usr/bin/env python3
"""產生含繁體字的 common 字型：common 字集 ∪ 簡轉繁（台灣）會用到的所有繁體字。

輸出 components/xiaozhi-fonts/cbin/font_noto_sans_common_<profile>.bin 與 charsets/common.json，
之後重跑 scripts/gen_s2t_table.py（對照表依新字集擴充），再 idf.py build。

前置：components/xiaozhi-fonts/source/ 放 Noto 靜態 Regular 字型（見 docs 或 get-noto 腳本）、node/npm。
需要 fonttools、opencc-python-reimplemented。
用法：python scripts/build_tw_font.py [--profile 20_4]
"""
import argparse
import json
import sys
from pathlib import Path

import opencc
from opencc import OpenCC

ROOT = Path(__file__).resolve().parent.parent
FONTS = ROOT / "components" / "xiaozhi-fonts"
sys.path.insert(0, str(FONTS / "scripts"))
import build as fontbuild  # noqa: E402  xiaozhi-fonts 官方建置腳本


def traditional_codepoints() -> set[int]:
    """OpenCC STCharacters 每個簡體字經 s2tw 轉出的單一繁體字。"""
    cc = OpenCC("s2tw")
    st = Path(opencc.__file__).parent / "dictionary" / "STCharacters.txt"
    out = set()
    for line in st.read_text(encoding="utf-8").splitlines():
        s = line.split("\t")[0]
        if len(s) == 1 and len(t := cc.convert(s)) == 1:
            out.add(ord(t))
    return out


def main() -> None:
    parser = argparse.ArgumentParser()
    # ponytail: 只產生板子用到的 profile；其他 profile 的 cbin 沒更新，換板子要把該 profile 也加進來
    parser.add_argument("--profile", action="append", default=None, help="text profile，例如 20_4（可重複）")
    args = parser.parse_args()
    profiles = set(args.profile or ["20_4"])
    manifest = fontbuild.load_json(FONTS / "manifest.json")
    common = set(json.loads((FONTS / "charsets" / "common.json").read_text(encoding="utf-8"))["codepoints"])
    extra = traditional_codepoints() - common
    print(f"common {len(common)} 字，加入繁體 {len(extra)} 字，profile {sorted(profiles)}")
    fontbuild.BUILD.mkdir(exist_ok=True)
    # bundle_id 與字集名稱維持 noto-v1／common：server 依 common 判斷缺字並推送點陣，我們是超集，不影響
    fontbuild.build_text_tier("common", manifest, common | extra, profiles)
    after = json.loads((FONTS / "charsets" / "common.json").read_text(encoding="utf-8"))
    print(f"完成：common.json {after['count']} 字（缺 {after.get('missing')} 字無字型可用）")


if __name__ == "__main__":
    main()
