# MeowKit-S3（双启动：ota_0 ＋ xiaozhi 在 ota_1）

[English](README.md) | [繁體中文](README.zh-TW.md) | [简体中文](README.zh-CN.md)

非官方的社区开发板支持，与 MeowKit 厂商、FeralCat 无隶属关系。

## 硬件

ESP32-S3-WROOM-1-N16R8，320×240 ST7789（用 LovyanGFX 驱动），FT6336 触摸。

| 项目 | 设置 |
|---|---|
| 电源 | AXP173(0x34)：开机最先把 DCDC1/LDO2/LDO3/LDO4 设为 3.3V |
| I2S | MCLK 15、BCLK 14、WS 13、DOUT 16→ES8311、DIN 3←ES7210 |
| PCA9557(0x19) | IO0 LCD RST、IO1 LCD CS（低电平选中）、IO3 NS4150B 功放（高电平开）、IO6 触摸 RST |
| 按键 | A=GPIO6 对话；B=GPIO4；摇杆上 12／下 18 音量 |

## 编译

需要 ESP-IDF。服务器地址写在 `sdkconfig.defaults.local`（不进 git；下面是假值）。没有这个文件时，固件会连接默认的 xiaozhi 服务器。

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

唤醒词在 `config.json`（「小墨小墨」「你好小智」）。这里的界面语言是繁体中文。

## 烧录到 ota_1

**不要**用 `idf.py flash`：它会把 `xiaozhi.bin` 写到 0x20000，覆盖 ota_0。烧录前先备份整颗 flash。

```bash
python -m esptool --chip esp32s3 -b 460800 write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m \
  0x0      build-meowkit/bootloader/bootloader.bin \
  0x8000   build-meowkit/partition_table/partition-table.bin \
  0x7A0000 build-meowkit/xiaozhi.bin \
  0xAA0000 build-meowkit/generated_assets.bin
```

如果设备仍启动 ota_0，手动选一次 ota_1：

```bash
python $IDF_PATH/components/app_update/otatool.py switch_ota_partition --slot 1
```

## 双启动

分区表 `partitions/v2/meowkit-s3-dualboot.csv`，两套固件必须用同一份。

| Partition | Offset | Size |
|---|---|---|
| ota_0 | 0x20000 | 0x780000 |
| ota_1 | 0x7A0000 | 0x300000 |
| assets | 0xAA0000 | 0x540000 |

ota_0 请自行准备：[原厂固件](https://github.com/mingolucky/meowkit-s3-firmware)或 [FeralCat](https://github.com/FeralDevs/FeralCat)。两者都没有开源授权，本仓库**不附其 bin 也不附源码**，请自行获取或编译。官方版本并非为这张分区表制作：ota_0 的固件需要符合此分区表、能把启动分区切到 ota_1，且不会自我更新覆盖 ota_1。

- `CONFIG_DISABLE_FIRMWARE_UPGRADE=y`：仍做版本检查，但不下载／写入固件
- `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=n`：两套固件互切不会触发回退

## 重启与切换

| 操作 | 结果 |
|---|---|
| 双击 B，或说「重新开机」 | 重启后仍在 xiaozhi |
| 长按 B 3 秒 | 切到 ota_0 |
| 用语音要求回原厂桌面 | MCP `self.system.switch_to_stock`（会先请你确认） |

## 已知限制

- 没有设备端 AEC（ES7210 播放回采未确认）
- 不读取电量
- 摇杆只用上／下
- 不支持 OTA 固件更新，用 USB 烧录
