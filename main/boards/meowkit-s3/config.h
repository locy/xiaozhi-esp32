#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

// MeowKit-S3（ESP32-S3-WROOM-1-N16R8）：硬體近似立創實戰派，差異見 README.md

#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// ES7210 是否接了播放回採未確認，先關閉（實機確認 MIC3 有回採再改 true 並開 USE_DEVICE_AEC）
#define AUDIO_INPUT_REFERENCE    false

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_15
#define AUDIO_I2S_GPIO_WS   GPIO_NUM_13
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_14
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_3
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_16

#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_1
#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_2
#define AUDIO_CODEC_ES8311_ADDR  ES8311_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR  0x82

#define PMU_AXP173_ADDR      0x34
#define IO_EXPANDER_ADDR     0x19
// PCA9557 腳位
#define IOEXP_LCD_RST        0
#define IOEXP_LCD_CS         1  // 低電位選取
#define IOEXP_PA_EN          3  // NS4150B 功放，高電位開
#define IOEXP_TOUCH_RST      6

#define BUTTON_A_GPIO        GPIO_NUM_6   // 對話鍵
#define BUTTON_B_GPIO        GPIO_NUM_4   // 長按 3 秒切回原廠
#define JOY_UP_GPIO          GPIO_NUM_12  // 音量 +
#define JOY_DOWN_GPIO        GPIO_NUM_18  // 音量 -

#define DISPLAY_WIDTH   320
#define DISPLAY_HEIGHT  240
// 方向由 LovyanGFX offset_rotation=3 決定（橫向），LVGL 端不再翻轉
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_SWAP_XY false

#define DISPLAY_DC_PIN    GPIO_NUM_39
#define DISPLAY_MOSI_PIN  GPIO_NUM_40
#define DISPLAY_SCLK_PIN  GPIO_NUM_41

#define DISPLAY_OFFSET_X  0
#define DISPLAY_OFFSET_Y  0

#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_42
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT true

#endif // _BOARD_CONFIG_H_
