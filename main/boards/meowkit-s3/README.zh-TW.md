# MeowKit-S3（雙開機：ota_0 ＋ xiaozhi 在 ota_1）

[English](README.md) | [繁體中文](README.zh-TW.md) | [简体中文](README.zh-CN.md)

非官方的社群板子支援，與 MeowKit 廠商、FeralCat 無隸屬關係。

## 硬體

ESP32-S3-WROOM-1-N16R8，320×240 ST7789（用 LovyanGFX 驅動），FT6336 觸控。

| 項目 | 設定 |
|---|---|
| 電源 | AXP173(0x34)：開機最先把 DCDC1/LDO2/LDO3/LDO4 設 3.3V |
| I2S | MCLK 15、BCLK 14、WS 13、DOUT 16→ES8311、DIN 3←ES7210 |
| PCA9557(0x19) | IO0 LCD RST、IO1 LCD CS（低選取）、IO3 NS4150B 功放（高開）、IO6 觸控 RST |
| 按鍵 | A=GPIO6 對話；B=GPIO4；搖桿上 12／下 18 音量 |

## 編譯

需要 ESP-IDF。伺服器位址寫在 `sdkconfig.defaults.local`（不進 git；下面是假值）。沒有這個檔案時，韌體會連預設的 xiaozhi 伺服器。

```bash
cat > sdkconfig.defaults.local <<'EOF'
CONFIG_OTA_URL="http://192.168.1.10:8003/xiaozhi/ota/"
EOF
```

```bash
. $IDF_PATH/export.sh
mkdir -p build-meowkit
{ echo CONFIG_BOARD_TYPE_MEOWKIT_S3=y; echo CONFIG_LANGUAGE_ZH_TW=y
  python3 -c "import json;print('\n'.join(json.load(open('main/boards/meowkit-s3/config.json'))['builds'][0]['sdkconfig_append']))"
} > build-meowkit/board.defaults
idf.py -B build-meowkit -D SDKCONFIG=build-meowkit/sdkconfig \
  -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;build-meowkit/board.defaults;sdkconfig.defaults.local" \
  -D IDF_TARGET=esp32s3 -D BOARD_NAME=meowkit-s3 build
```

喚醒詞在 `config.json`（「小墨小墨」「你好小智」）。這裡的介面語言是繁體中文。

## 燒錄到 ota_1

**不要**用 `idf.py flash`：它會把 `xiaozhi.bin` 寫到 0x20000，蓋掉 ota_0。燒錄前先備份整顆 flash。

```bash
python -m esptool --chip esp32s3 -b 460800 write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m \
  0x0      build-meowkit/bootloader/bootloader.bin \
  0x8000   build-meowkit/partition_table/partition-table.bin \
  0x7A0000 build-meowkit/xiaozhi.bin \
  0xAA0000 build-meowkit/generated_assets.bin
```

若裝置仍開到 ota_0，手動選一次 ota_1：

```bash
python $IDF_PATH/components/app_update/otatool.py switch_ota_partition --slot 1
```

## 雙開機

分割表 `partitions/v2/meowkit-s3-dualboot.csv`，兩套韌體必須用同一份。

| Partition | Offset | Size |
|---|---|---|
| ota_0 | 0x20000 | 0x780000 |
| ota_1 | 0x7A0000 | 0x300000 |
| assets | 0xAA0000 | 0x540000 |

ota_0 請自行準備：[原廠韌體](https://github.com/mingolucky/meowkit-s3-firmware)或 [FeralCat](https://github.com/FeralDevs/FeralCat)。兩者都沒有開源授權，本 repository **不附其 bin 也不附原始碼**，請自行取得或編譯。官方版本並非為這張分割表製作：ota_0 的韌體需要符合此分割表、能把開機分區切到 ota_1，且不會自我更新蓋掉 ota_1。

- `CONFIG_DISABLE_FIRMWARE_UPGRADE=y`：仍做版本檢查，但不下載／寫入韌體
- `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=n`：兩套韌體互切不會觸發退回

## 重開機與切換

| 操作 | 結果 |
|---|---|
| 雙擊 B，或說「重新開機」 | 重開後仍在 xiaozhi |
| 長按 B 3 秒 | 切到 ota_0 |
| 用語音要求回原廠桌面 | MCP `self.system.switch_to_stock`（會先請你確認） |

## 已知限制

- 沒有裝置端 AEC（ES7210 播放回採未確認）
- 不讀電量
- 搖桿只用上／下
- 不支援 OTA 韌體更新，用 USB 燒錄
