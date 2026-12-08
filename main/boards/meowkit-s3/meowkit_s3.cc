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
#include <esp_lcd_panel_interface.h>
#include <esp_lcd_panel_io_interface.h>
#include <driver/i2c_master.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_lvgl_port.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>
// LovyanGFX 標頭內用了 VLA／alloca，main 的 -Werror 會擋，只在引入處放行
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wvla"
#pragma GCC diagnostic ignored "-Walloca"
#include <LovyanGFX.hpp>
#pragma GCC diagnostic pop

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

// 螢幕走 LovyanGFX：IDF 內建 esp_lcd_st7789 在這塊板子背光亮但全黑，原廠與 FeralCat 用 LovyanGFX 正常。
// 參數照原廠 src/bsp/porting/display.hpp；CS／RST 在 PCA9557 上，由 Pca9557 建構時處理。
class MeowKitLgfx : public lgfx::LGFX_Device {
    lgfx::Panel_ST7789 panel_;
    lgfx::Bus_SPI bus_;

public:
    MeowKitLgfx() {
        auto bus_cfg = bus_.config();
        bus_cfg.spi_host = SPI2_HOST;
        bus_cfg.spi_mode = 0;
        bus_cfg.freq_write = 80000000;
        bus_cfg.freq_read = 16000000;
        bus_cfg.spi_3wire = false;
        bus_cfg.use_lock = true;
        bus_cfg.dma_channel = SPI_DMA_CH_AUTO;
        bus_cfg.pin_sclk = DISPLAY_SCLK_PIN;
        bus_cfg.pin_mosi = DISPLAY_MOSI_PIN;
        bus_cfg.pin_miso = -1;
        bus_cfg.pin_dc = DISPLAY_DC_PIN;
        bus_.config(bus_cfg);
        panel_.setBus(&bus_);

        auto panel_cfg = panel_.config();
        panel_cfg.pin_cs = -1;
        panel_cfg.pin_rst = -1;
        panel_cfg.pin_busy = -1;
        panel_cfg.panel_width = 240;
        panel_cfg.panel_height = 320;
        panel_cfg.offset_x = 0;
        panel_cfg.offset_y = 0;
        panel_cfg.offset_rotation = 3;  // rotation 0 即橫向 320×240
        panel_cfg.dummy_read_pixel = 8;
        panel_cfg.dummy_read_bits = 1;
        panel_cfg.readable = false;
        panel_cfg.invert = true;
        panel_cfg.rgb_order = false;
        panel_cfg.dlen_16bit = false;
        panel_cfg.bus_shared = false;
        panel_.config(panel_cfg);
        setPanel(&panel_);
    }
};

// 把 LovyanGFX 包成 esp_lcd panel／panel_io，讓共用的 SpiLcdDisplay 與 esp_lvgl_port 原封不動使用。
// 送像素是同步的（pushImage 回來就送完），所以送完直接呼叫 on_color_trans_done 通知 LVGL。
struct LgfxLcdAdapter {
    esp_lcd_panel_t panel = {};
    esp_lcd_panel_io_t io = {};
    MeowKitLgfx* lcd = nullptr;
    esp_lcd_panel_io_color_trans_done_cb_t done_cb = nullptr;
    void* done_ctx = nullptr;

    explicit LgfxLcdAdapter(MeowKitLgfx* lgfx) : lcd(lgfx) {
        panel.user_data = this;
        panel.reset = [](esp_lcd_panel_t*) { return ESP_OK; };
        panel.init = [](esp_lcd_panel_t*) { return ESP_OK; };
        panel.del = [](esp_lcd_panel_t*) { return ESP_OK; };
        panel.draw_bitmap = [](esp_lcd_panel_t* p, int x1, int y1, int x2, int y2, const void* data) {
            auto self = static_cast<LgfxLcdAdapter*>(p->user_data);
            // esp_lvgl_port 已開 swap_bytes，資料是大端 RGB565，正好是 swap565_t
            self->lcd->pushImage(x1, y1, x2 - x1, y2 - y1, static_cast<const lgfx::swap565_t*>(data));
            if (self->done_cb) {
                self->done_cb(&self->io, nullptr, self->done_ctx);
            }
            return ESP_OK;
        };
        // 方向固定由 LovyanGFX offset_rotation 決定，以下皆不需處理
        panel.mirror = [](esp_lcd_panel_t*, bool, bool) { return ESP_OK; };
        panel.swap_xy = [](esp_lcd_panel_t*, bool) { return ESP_OK; };
        panel.set_gap = [](esp_lcd_panel_t*, int, int) { return ESP_OK; };
        panel.invert_color = [](esp_lcd_panel_t*, bool) { return ESP_OK; };
        panel.disp_on_off = [](esp_lcd_panel_t*, bool) { return ESP_OK; };
        panel.disp_sleep = [](esp_lcd_panel_t* p, bool sleep) {
            auto self = static_cast<LgfxLcdAdapter*>(p->user_data);
            sleep ? self->lcd->sleep() : self->lcd->wakeup();
            return ESP_OK;
        };

        io.tx_param = [](esp_lcd_panel_io_t*, int, const void*, size_t) { return ESP_OK; };
        io.tx_color = [](esp_lcd_panel_io_t*, int, const void*, size_t) { return ESP_OK; };
        io.del = [](esp_lcd_panel_io_t*) { return ESP_OK; };
        io.register_event_callbacks = [](esp_lcd_panel_io_t* i, const esp_lcd_panel_io_callbacks_t* cbs, void* ctx) {
            auto self = reinterpret_cast<LgfxLcdAdapter*>(reinterpret_cast<char*>(i) - offsetof(LgfxLcdAdapter, io));
            self->done_cb = cbs->on_color_trans_done;
            self->done_ctx = ctx;
            return ESP_OK;
        };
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
        // 雙擊 B：重開機，仍留在 xiaozhi（開機分區不變）
        button_b_.OnDoubleClick([this]() { Reboot(); });
        joy_up_.OnClick([this]() { ChangeVolume(10); });
        joy_down_.OnClick([this]() { ChangeVolume(-10); });
    }

    void InitializeDisplay() {
        // 比照原廠：init → 先清黑 → 之後才開背光（RestoreBrightness 在建構子最後），避免殘影
        auto lcd = new MeowKitLgfx();
        if (!lcd->init()) {
            ESP_LOGE(TAG, "LovyanGFX init failed");
        }
        lcd->setRotation(0);
        lcd->fillScreen(TFT_BLACK);
        auto adapter = new LgfxLcdAdapter(lcd);
        display_ = new SpiLcdDisplay(&adapter->io, &adapter->panel,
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

    void Reboot() {
        GetDisplay()->ShowNotification("重新開機…");
        Application::GetInstance().Schedule([]() {
            vTaskDelay(pdMS_TO_TICKS(800));
            esp_restart();
        });
    }

    void InitializeTools() {
        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.system.reboot",
            "重新開機（仍留在 AI 語音，不切回原廠桌面）。使用者說「重新開機」「重開」時使用。",
            PropertyList(), [this](const PropertyList& properties) -> ReturnValue {
                Reboot();  // 延遲 800ms，讓 MCP 回應先送出
                return true;
            });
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
        InitializeDisplay();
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
