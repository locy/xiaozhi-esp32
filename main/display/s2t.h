// 對話文字簡轉繁（台灣用字）：xiaozhi server 的 STT／LLM 文字是簡體，zh-TW 介面顯示前轉換。
// ponytail: 單字對照（取最常用候選），一簡多繁（干→乾/幹）可能選錯；要更準再換詞組級轉換。
// ponytail: 只收字型裡有的繁體字（843 組），缺字保留簡體；要補齊就產生含繁體的自訂字型後重跑 gen_s2t_table.py。
#pragma once
#include <algorithm>
#include <string>

#include "s2t_table.h"

inline std::string S2T(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        unsigned char c = in[i];
        // 只處理 3 位元組 UTF-8（BMP 的 CJK）；其他原樣複製
        if ((c & 0xF0) == 0xE0 && i + 2 < in.size()) {
            uint16_t cp = ((c & 0x0F) << 12) | ((in[i + 1] & 0x3F) << 6) | (in[i + 2] & 0x3F);
            auto it = std::lower_bound(std::begin(kS2TTable), std::end(kS2TTable), cp,
                                       [](const uint16_t (&e)[2], uint16_t v) { return e[0] < v; });
            if (it != std::end(kS2TTable) && (*it)[0] == cp) {
                uint16_t t = (*it)[1];
                out += static_cast<char>(0xE0 | (t >> 12));
                out += static_cast<char>(0x80 | ((t >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (t & 0x3F));
            } else {
                out.append(in, i, 3);
            }
            i += 3;
        } else {
            out += in[i++];
        }
    }
    return out;
}
