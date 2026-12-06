#!/bin/bash
# yunliao-s3 發版到自架 xiaozhi-server：放進 data/bin，裝置開機檢查到比自己新的版本就自動 Wi-Fi 更新。
# 用法：先 idf.py build，再 scripts/release_yunliao.sh（版本取 CMakeLists.txt 的 PROJECT_VER，每次發版要遞增）
set -euo pipefail
cd "$(dirname "$0")/.."
ver=$(sed -n 's/^set(PROJECT_VER "\([^"]*\)").*/\1/p' CMakeLists.txt)
built=$(strings build/xiaozhi.bin | grep -m1 -x "$ver" || true)
[ -n "$built" ] || { echo "build/xiaozhi.bin 不是 $ver，先 idf.py build" >&2; exit 1; }
dst="${XIAOZHI_SERVER_BIN:-$HOME/ai/xiaozhi-server/data/bin}/yunliao-s3_$ver.bin"
[ ! -e "$dst" ] || { echo "已有 $dst，先遞增 CMakeLists.txt 的 PROJECT_VER" >&2; exit 1; }
cp build/xiaozhi.bin "$dst.tmp" && mv "$dst.tmp" "$dst"  # 先寫暫存再 rename，server 不會讀到半個檔
echo "已發版 $dst；裝置下次開機或說「重新開機」就會更新"
