# MeowKit-S3 (dual boot: ota_0 + xiaozhi on ota_1)

[English](README.md) | [繁體中文](README.zh-TW.md) | [简体中文](README.zh-CN.md)

Unofficial community board support, not affiliated with the MeowKit vendor or FeralCat.

## Hardware

ESP32-S3-WROOM-1-N16R8, 320×240 ST7789 (driven by LovyanGFX), FT6336 touch.

| Item | Setup |
|---|---|
| Power | AXP173 (0x34): DCDC1/LDO2/LDO3/LDO4 set to 3.3V first at boot |
| I2S | MCLK 15, BCLK 14, WS 13, DOUT 16→ES8311, DIN 3←ES7210 |
| PCA9557 (0x19) | IO0 LCD RST, IO1 LCD CS (active low), IO3 NS4150B amplifier (active high), IO6 touch RST |
| Buttons | A=GPIO6 talk; B=GPIO4; joystick up 12 / down 18 volume |

## Build

ESP-IDF required. Put your server address in `sdkconfig.defaults.local` (git-ignored; placeholder below). Without it the firmware uses the default xiaozhi server.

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

Wake words are set in `config.json` (「小墨小墨」「你好小智」). The UI language here is Traditional Chinese.

## Flash to ota_1

Do **not** use `idf.py flash`: it writes `xiaozhi.bin` to 0x20000 and overwrites ota_0. Back up the whole flash first.

```bash
python -m esptool --chip esp32s3 -b 460800 write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m \
  0x0      build-meowkit/bootloader/bootloader.bin \
  0x8000   build-meowkit/partition_table/partition-table.bin \
  0x7A0000 build-meowkit/xiaozhi.bin \
  0xAA0000 build-meowkit/generated_assets.bin
```

If the device still boots ota_0, select ota_1 once:

```bash
python $IDF_PATH/components/app_update/otatool.py switch_ota_partition --slot 1
```

## Dual boot

Partition table `partitions/v2/meowkit-s3-dualboot.csv`. Both firmwares must use this same table.

| Partition | Offset | Size |
|---|---|---|
| ota_0 | 0x20000 | 0x780000 |
| ota_1 | 0x7A0000 | 0x300000 |
| assets | 0xAA0000 | 0x540000 |

ota_0 is yours to provide: the [stock firmware](https://github.com/mingolucky/meowkit-s3-firmware) or [FeralCat](https://github.com/FeralDevs/FeralCat). Neither has an open-source license, so this repository ships **no binaries and no source** of them: obtain or build them yourself. Their official builds are not made for this partition table: you need an ota_0 build that fits it, can switch the boot partition to ota_1, and does not self-update over ota_1.

- `CONFIG_DISABLE_FIRMWARE_UPGRADE=y`: version check still runs, but no firmware is downloaded or written
- `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=n`: switching firmwares does not trigger a rollback

## Reboot and switching

| Action | Result |
|---|---|
| Double-click B, or say 「重新開機」 | Restart and stay in xiaozhi |
| Hold B for 3 s | Switch to ota_0 |
| Ask by voice to return to the stock desktop | MCP `self.system.switch_to_stock` (asks for confirmation) |

## Known limitations

- No device-side AEC (ES7210 playback loopback not verified)
- No battery level reading
- Joystick: only up / down are used
- No OTA firmware update; flash over USB
