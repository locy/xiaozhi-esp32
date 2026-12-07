# MeowKit-S3（雙開機：原廠 ota_0 ＋ xiaozhi ota_1）

ESP32-S3-WROOM-1-N16R8。以立創實戰派為底，差異：

| 項目 | 設定 |
|---|---|
| 電源 | AXP173(0x34)：開機最先把 DCDC1/LDO2/LDO3/LDO4 設 3.3V 並致能 |
| I2S | MCLK 15、BCLK 14、WS 13、DOUT 16→ES8311、DIN 3←ES7210（未開回採／裝置端 AEC，待實機確認） |
| PCA9557(0x19) | IO0 LCD RST、IO1 LCD CS（低選取）、IO3 NS4150B 功放（高開）、IO6 觸控 RST |
| 按鍵 | A=GPIO6 對話；B=GPIO4 長按 3 秒切回原廠；搖桿上 12／下 18 音量 ± |

- 分割表：`partitions/v2/meowkit-s3-dualboot.csv`（與原廠共用，不可改 offset/size）
- `CONFIG_DISABLE_FIRMWARE_UPGRADE=y`：仍做版本檢查（WebSocket 設定、啟用碼），但不下載／寫入韌體，避免寫進 ota_0 蓋掉原廠
- `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=n`：兩套韌體互切時，bootloader 不會因「未標記有效」把開機分區退回
- 切回原廠：長按 B 3 秒，或 MCP `self.system.switch_to_stock`

## 建置（獨立 build 目錄，語言用建置參數帶 zh-TW）

```bash
source ~/esp/esp-idf/export.sh
mkdir -p build-meowkit
{ echo CONFIG_BOARD_TYPE_MEOWKIT_S3=y; echo CONFIG_LANGUAGE_ZH_TW=y
  python3 -c "import json;print('\n'.join(json.load(open('main/boards/meowkit-s3/config.json'))['builds'][0]['sdkconfig_append']))"
} > build-meowkit/board.defaults
idf.py -B build-meowkit -D SDKCONFIG=build-meowkit/sdkconfig \
  -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;build-meowkit/board.defaults" \
  -D IDF_TARGET=esp32s3 -D BOARD_NAME=meowkit-s3 build
```

## 燒錄（注意：不要用 idf.py flash，它會把 xiaozhi.bin 寫到 0x20000 蓋掉原廠）

```bash
python -m esptool --chip esp32s3 -b 460800 write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m \
  0x0      build-meowkit/bootloader/bootloader.bin \
  0x8000   build-meowkit/partition_table/partition-table.bin \
  0x7A0000 build-meowkit/xiaozhi.bin \
  0xAA0000 build-meowkit/generated_assets.bin
```
