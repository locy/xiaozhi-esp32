#include "wifi_board.h"
#include "codecs/box_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "i2c_device.h"
#include "mcp_server.h"
#include "assets/lang_config.h"

#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_lcd_panel_vendor.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_lvgl_port.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>

#define TAG "MeowKitS3"

// AXP173 電源管理：DCDC1、LDO2、LDO3、LDO4 供電給整板，必須最先開
class Axp173 : public I2cDevice {
public:
    Axp173(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        // 3.3V：DCDC1／LDO4 為 0.7V + 25mV × N（N=104），LDO2／LDO3 為 1.8V + 100mV × N（N=15）
        WriteReg(0x26, (ReadReg(0x26) & 0x80) | 104);  // DCDC1
        WriteReg(0x27, (ReadReg(0x27) & 0x80) | 104);  // LDO4
        WriteReg(0x28, 0xFF);                          // LDO2（高 4 位）＋ LDO3（低 4 位）
        // REG 0x12 bit0 DCDC1、bit1 LDO4、bit2 LDO2、bit3 LDO3
        WriteReg(0x12, ReadReg(0x12) | 0x0F);
        vTaskDelay(pdMS_TO_TICKS(20));  // 等輸出穩定
    }
};

class Pca9557 : public I2cDevice {
public:
    Pca9557(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        // 先輸出：CS 高（不選取）、LCD/觸控 RST 低（重置中）、功放關
        WriteReg(0x01, 1 << IOEXP_LCD_CS);
        // 方向：IO0/1/3/6 輸出，其他（含 IO2 外接 flash CS）維持輸入
        WriteReg(0x03, (uint8_t)~((1 << IOEXP_LCD_RST) | (1 << IOEXP_LCD_CS) | (1 << IOEXP_PA_EN) | (1 << IOEXP_TOUCH_RST)));
        vTaskDelay(pdMS_TO_TICKS(20));
        SetOutputState(IOEXP_LCD_RST, 1);
        SetOutputState(IOEXP_TOUCH_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(120));  // ST7789 約 120ms、FT6336 約 100ms
        SetOutputState(IOEXP_LCD_CS, 0);
    }

    void SetOutputState(uint8_t bit, uint8_t level) {
        uint8_t data = ReadReg(0x01);
        data = (data & ~(1 << bit)) | (level << bit);
        WriteReg(0x01, data);
    }
};

class MeowKitAudioCodec : public BoxAudioCodec {
private:
    Pca9557* pca9557_;

public:
    MeowKitAudioCodec(i2c_master_bus_handle_t i2c_bus, Pca9557* pca9557)
        : BoxAudioCodec(i2c_bus, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
                        AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
                        AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN, GPIO_NUM_NC,
                        AUDIO_CODEC_ES8311_ADDR, AUDIO_CODEC_ES7210_ADDR, AUDIO_INPUT_REFERENCE),
          pca9557_(pca9557) {}

    virtual void EnableOutput(bool enable) override {
        BoxAudioCodec::EnableOutput(enable);
        pca9557_->SetOutputState(IOEXP_PA_EN, enable ? 1 : 0);
    }
};

class MeowKitS3Board : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Button button_a_;
    Button button_b_;
    Button joy_up_;
    Button joy_down_;
    Display* display_;
    Pca9557* pca9557_;

    // 切回 ota_0 的原廠韌體；成功不返回
    static bool SwitchToStock() {
        auto stock = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
        if (stock == nullptr) {
            ESP_LOGE(TAG, "ota_0 partition not found");
            return false;
        }
        esp_err_t err = esp_ota_set_boot_partition(stock);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Set boot partition to ota_0 failed: %s", esp_err_to_name(err));
            return false;
        }
        ESP_LOGI(TAG, "Boot partition set to ota_0, restarting to stock firmware");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
        return true;
    }

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)1,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));

        // ponytail: AXP173 只用一次，建完就丟；要讀電量時再改成成員
        Axp173 pmu(i2c_bus_, PMU_AXP173_ADDR);
        pca9557_ = new Pca9557(i2c_bus_, IO_EXPANDER_ADDR);
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = GPIO_NUM_40;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = GPIO_NUM_41;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void ChangeVolume(int delta) {
        auto codec = GetAudioCodec();
        int volume = codec->output_volume() + delta;
        volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
        codec->SetOutputVolume(volume);
        GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
    }

    void InitializeButtons() {
        button_a_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
        button_b_.OnLongPress([]() {
            SwitchToStock();
        });
        joy_up_.OnClick([this]() { ChangeVolume(10); });
        joy_down_.OnClick([this]() { ChangeVolume(-10); });
    }

    void InitializeSt7789Display() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // CS／RST 都在 PCA9557 上，已在 Pca9557 建構時處理
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = GPIO_NUM_NC;
        io_config.dc_gpio_num = GPIO_NUM_39;
        io_config.spi_mode = 0;  // 與原廠 LovyanGFX 設定一致（立創板是 2，這塊面板用 2 會全黑）
        io_config.pclk_hz = 80 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        // esp_lcd 內建 ST7789 只送 SLPOUT/MADCTL/COLMOD；這塊面板還需要電壓／porch／gamma 設定，
        // 否則背光亮但畫面全黑。暫存器值取自原廠 LovyanGFX Panel_ST7789 的初始化表（硬體參數）。
        struct LcdCmd { uint8_t cmd; uint8_t len; uint8_t data[14]; };
        static const LcdCmd kInitCmds[] = {
            {0xB2, 5, {0x0C, 0x0C, 0x00, 0x33, 0x33}},  // PORCTRL
            {0xB7, 1, {0x35}},                          // GCTRL
            {0xBB, 1, {0x28}},                          // VCOMS
            {0xC0, 1, {0x0C}},                          // LCMCTRL
            {0xC2, 2, {0x01, 0xFF}},                    // VDVVRHEN
            {0xC3, 1, {0x10}},                          // VRHS
            {0xC4, 1, {0x20}},                          // VDVSET
            {0xC6, 1, {0x0F}},                          // FRCTR2 60Hz
            {0xD0, 2, {0xA4, 0xA1}},                    // PWCTRL1
            {0xE0, 14, {0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x32, 0x44, 0x42, 0x06, 0x0E, 0x12, 0x14, 0x17}},
            {0xE1, 14, {0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x31, 0x54, 0x47, 0x0E, 0x1C, 0x17, 0x1B, 0x1E}},
        };
        for (const auto& c : kInitCmds) {
            ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(panel_io, c.cmd, c.data, c.len));
        }
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(panel_io, 0x11, nullptr, 0));  // SLPOUT
        vTaskDelay(pdMS_TO_TICKS(130));
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(panel_io, 0x38, nullptr, 0));  // IDMOFF
        esp_lcd_panel_invert_color(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);

        display_ = new SpiLcdDisplay(panel_io, panel,
            DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeTouch() {
        esp_lcd_touch_handle_t tp = nullptr;
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_HEIGHT,
            .y_max = DISPLAY_WIDTH,
            .rst_gpio_num = GPIO_NUM_NC,  // 由 PCA9557 IO6 重置
            .int_gpio_num = GPIO_NUM_NC,
            .levels = {
                .reset = 0,
                .interrupt = 0,
            },
            .flags = {
                .swap_xy = 1,
                .mirror_x = 1,
                .mirror_y = 0,
            },
        };
        esp_lcd_panel_io_handle_t tp_io_handle = NULL;
        esp_lcd_panel_io_i2c_config_t tp_io_config = {
            .dev_addr = ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS,
            .control_phase_bytes = 1,
            .dc_bit_offset = 0,
            .lcd_cmd_bits = 8,
            .flags = {
                .disable_control_phase = 1,
            }
        };
        tp_io_config.scl_speed_hz = 400000;

        if (esp_lcd_new_panel_io_i2c(i2c_bus_, &tp_io_config, &tp_io_handle) != ESP_OK) {
            ESP_LOGW(TAG, "Failed to create touch panel IO, continuing without touch");
            return;
        }
        if (esp_lcd_touch_new_i2c_ft5x06(tp_io_handle, &tp_cfg, &tp) != ESP_OK || tp == nullptr) {
            ESP_LOGW(TAG, "FT6336 touch controller not found, continuing without touch");
            esp_lcd_panel_io_del(tp_io_handle);
            return;
        }

        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = tp,
        };
        if (touch_cfg.disp) {
            lvgl_port_add_touch(&touch_cfg);
        } else {
            ESP_LOGE(TAG, "Touch display is not initialized");
        }
    }

    void InitializeTools() {
        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.system.switch_to_stock",
            "切回原廠桌面：結束對話，重新開機進入 MeowKit 原廠韌體。\n"
            "**注意** 執行前必須先請使用者確認。",
            PropertyList(), [](const PropertyList& properties) -> ReturnValue {
                // 等 MCP 回應送出後再在主迴圈切換重開
                Application::GetInstance().Schedule([]() {
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    SwitchToStock();
                });
                return true;
            });
    }

public:
    MeowKitS3Board()
        : button_a_(BUTTON_A_GPIO),
          button_b_(BUTTON_B_GPIO, false, 3000),
          joy_up_(JOY_UP_GPIO),
          joy_down_(JOY_DOWN_GPIO) {
        InitializeI2c();
        InitializeSpi();
        InitializeSt7789Display();
        InitializeTouch();
        InitializeButtons();
        InitializeTools();
        GetBacklight()->RestoreBrightness();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static MeowKitAudioCodec audio_codec(i2c_bus_, pca9557_);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
};

DECLARE_BOARD(MeowKitS3Board);
