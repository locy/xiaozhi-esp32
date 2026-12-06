#include <cstring>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include "settings.h"
#include "application.h"
#include "assets/lang_config.h"
#include "button.h"
#include "codecs/es8388_audio_codec.h"
#include "config.h"
#include "display/lcd_display.h"
#include "dual_network_board.h"
#include "lvgl_theme.h"
#include "power_manager.h"
#include "weather_standby.h"
#include "alarm.h"
#include "power_save_timer.h"
#include "mcp_server.h"

#define TAG "YunliaoS3"

LV_FONT_DECLARE(font_ota_80);  // font_ota_80.c：Material Symbols「construction」單一 glyph，參數見檔頭
#define ICON_CONSTRUCTION "\xEE\xA8\xBC"  // ea3c

static void Hammer(void* obj, int32_t v) {
    lv_obj_set_style_transform_rotation(static_cast<lv_obj_t*>(obj), v, 0);
}

class YunliaoDisplay : public SpiLcdDisplay {
private:
    bool ota_icon_shown_ = false;
    lv_color_t saved_color_ = lv_color_white();

public:
    YunliaoDisplay(esp_lcd_panel_io_handle_t io_handle,
                     esp_lcd_panel_handle_t panel_handle,
                     int width,
                     int height,
                     int offset_x,
                     int offset_y,
                     bool mirror_x,
                     bool mirror_y,
                     bool swap_xy)
        : SpiLcdDisplay(io_handle, panel_handle, width, height, offset_x, offset_y, mirror_x, mirror_y, swap_xy) {
    }

    // OTA／接線燒錄（emotion "download"）改顯示施工圖示，並像敲打般擺動
    virtual bool SetEmotion(const char* emotion) override {
        if (emoji_label_ == nullptr || strcmp(emotion, "download") != 0) {
            if (emoji_label_ != nullptr && ota_icon_shown_) {
                DisplayLockGuard lock(this);
                lv_anim_delete(emoji_label_, Hammer);
                lv_obj_set_style_transform_rotation(emoji_label_, 0, 0);
                lv_obj_set_style_text_color(emoji_label_, saved_color_, 0);
                ota_icon_shown_ = false;
            }
            return SpiLcdDisplay::SetEmotion(emotion);
        }
        DisplayLockGuard lock(this);
        if (gif_controller_) {
            gif_controller_->Stop();
            gif_controller_.reset();
        }
        if (!ota_icon_shown_) {
            saved_color_ = lv_obj_get_style_text_color(emoji_label_, LV_PART_MAIN);
            ota_icon_shown_ = true;
        }
        lv_obj_set_style_text_font(emoji_label_, &font_ota_80, 0);
        lv_obj_set_style_text_color(emoji_label_, lv_color_hex(0xFFB300), 0);
        lv_label_set_text(emoji_label_, ICON_CONSTRUCTION);
        emotion_uses_image_ = false;
        ShowEmotion();
        lv_obj_update_layout(emoji_label_);
        lv_obj_set_style_transform_pivot_x(emoji_label_, lv_obj_get_width(emoji_label_) / 2, 0);
        lv_obj_set_style_transform_pivot_y(emoji_label_, lv_obj_get_height(emoji_label_) / 2, 0);
        if (lv_anim_get(emoji_label_, Hammer) == nullptr) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, emoji_label_);
            lv_anim_set_exec_cb(&a, Hammer);
            lv_anim_set_values(&a, -120, 60);  // 0.1° 單位：往下敲快、抬起慢
            lv_anim_set_duration(&a, 150);
            lv_anim_set_reverse_duration(&a, 350);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_start(&a);
        }
        return true;
    }

    virtual void SetupUI() override {
        SpiLcdDisplay::SetupUI();
        auto& theme_manager = LvglThemeManager::GetInstance();
        auto theme = theme_manager.GetTheme("dark");
        if (theme != nullptr) {
            SetTheme(theme);
        }
    }
};

class YunliaoS3 : public DualNetworkBoard {
   private:
    i2c_master_bus_handle_t codec_i2c_bus_;
    Button boot_button_;
    YunliaoDisplay* display_;
    PowerSaveTimer* power_save_timer_;
    PowerManager* power_manager_;
    WeatherStandby* weather_standby_ = nullptr;
    AlarmManager* alarm_ = nullptr;
    static constexpr int kStandbyBrightness = 30;  // 天氣待機畫面亮度（原本省電只調到 10，看不清楚）

    void InitializePowerSaveTimer() {
        power_save_timer_ = new PowerSaveTimer(-1, 60, 600);
        power_save_timer_->OnEnterSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(true);
            if (weather_standby_) {
                weather_standby_->Show();
            }
            GetBacklight()->SetBrightness(kStandbyBrightness);
        });
        power_save_timer_->OnExitSleepMode([this]() {
            if (weather_standby_) {
                weather_standby_->Hide();
            }
            GetDisplay()->SetPowerSaveMode(false);
            GetBacklight()->RestoreBrightness();
        });
        power_save_timer_->OnShutdownRequest([this]() {
            // 充電中不關機：待機畫面持續顯示天氣；只有用電池時閒置太久才關機
            if (!power_manager_->IsDischarging()) {
                return;
            }
            ESP_LOGI(TAG, "Shutting down");
            power_manager_->Sleep();
        });
        power_save_timer_->SetEnabled(true);
    }

    void InitializeI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags =
                {
                    .enable_internal_pullup = 1,
                },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_PIN_MOSI;
        buscfg.miso_io_num = DISPLAY_SPI_PIN_MISO;
        buscfg.sclk_io_num = DISPLAY_SPI_PIN_SCLK;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz =
            DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(
            spi_bus_initialize(DISPLAY_SPI_LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            power_save_timer_->WakeUp();
            if (alarm_ && alarm_->StopRinging()) {
                return;  // 鬧鐘響時按鍵只停鈴，不進對話
            }
            auto& app = Application::GetInstance();
            app.ToggleChatState();
        });
        boot_button_.OnDoubleClick([this]() {
            ESP_LOGI(TAG, "Button OnDoubleClick");
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting ||
                app.GetDeviceState() == kDeviceStateWifiConfiguring) {
                SwitchNetworkType();
            }else if(app.GetDeviceState() == kDeviceStateIdle){
                bool enableAec = app.GetAecMode() == kAecOff;
                SetAecMode(enableAec);
                Settings settings("aec", true);
                settings.SetInt("mode", enableAec);
            }
        });
        boot_button_.OnMultipleClick(
            [this]() {
                ESP_LOGI(TAG, "Button OnThreeClick");
                if (GetNetworkType() == NetworkType::WIFI) {
                    auto& wifi_board =
                        static_cast<WifiBoard&>(GetCurrentBoard());
                    wifi_board.EnterWifiConfigMode();
                }
            }, 3);
        boot_button_.OnLongPress([this]() {
            ESP_LOGI(TAG, "Button LongPress to Sleep");
            display_->SetStatus(Lang::Strings::PLEASE_WAIT);
            vTaskDelay(pdMS_TO_TICKS(2000));
            power_manager_->Sleep();
        });
    }
    void InitializeSt7789Display() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = static_cast<gpio_num_t>(DISPLAY_SPI_PIN_LCD_CS);
        io_config.dc_gpio_num = static_cast<gpio_num_t>(DISPLAY_SPI_PIN_LCD_DC);
        io_config.spi_mode = 3;
        io_config.pclk_hz = DISPLAY_SPI_CLOCK_HZ;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(DISPLAY_SPI_LCD_HOST,
                                                 &io_config, &panel_io));

        // 初始化液晶屏驱动芯片ST7789
        ESP_LOGD(TAG, "Install LCD driver");
        Settings settings("display", false);
        bool currentIpsMode = settings.GetBool("ips_mode", DISPLAY_INVERT_COLOR);
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = static_cast<gpio_num_t>(DISPLAY_SPI_PIN_LCD_RST);
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER_COLOR;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(
            esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, currentIpsMode);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        display_ = new YunliaoDisplay(panel_io, panel, DISPLAY_WIDTH,
                                     DISPLAY_HEIGHT, DISPLAY_OFFSET_X,
                                     DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                     DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }
    void InitializeTools(){
        auto& mcp_server = McpServer::GetInstance();
        
        mcp_server.AddTool("self.system.set_aec",
            "Enable or disable voice interruption mode (AEC:Acoustic Echo Cancellation). When enabled, the device can detect voice interruptions and respond accordingly.",
            PropertyList({
                Property("enable", kPropertyTypeBoolean)
            }), [this](const PropertyList& properties) {
                bool enable = properties["enable"].value<bool>();
                SetAecMode(enable);
                Settings settings("aec", true);
                settings.SetInt("mode", enable);
                return true;
            });

        mcp_server.AddTool("self.weather.set_location",
            "設定螢幕天氣待機畫面要顯示哪個臺灣縣市的天氣（例如臺中市、高雄市、台北）。"
            "使用者要求更改待機畫面、螢幕或桌面天氣的地點時呼叫；只是詢問某地天氣不要呼叫。"
            "Set the Taiwan county/city shown on the weather standby screen.",
            PropertyList({
                Property("location", kPropertyTypeString)
            }), [this](const PropertyList& properties) -> ToolResult {
                std::string message;
                if (!weather_standby_->SetCounty(properties["location"].value<std::string>(), message)) {
                    return std::unexpected(message);
                }
                return message;
            });

        mcp_server.AddTool("self.alarm.set_alarm",
            "設定鬧鐘：在指定的時:分響鈴（24 小時制，例如早上 7 點＝7:00、晚上 9 點半＝21:30）。"
            "repeat_daily=true 表示每天重複。label 是鬧鐘名稱，例如「起床」，可空白。"
            "Set an alarm at hour:minute (24h).",
            PropertyList({
                Property("hour", kPropertyTypeInteger, 0, 23),
                Property("minute", kPropertyTypeInteger, 0, 59),
                Property("repeat_daily", kPropertyTypeBoolean, false),
                Property("label", kPropertyTypeString, std::string(""))
            }), [this](const PropertyList& p) -> ToolResult {
                std::string msg = alarm_->AddAlarm(p["hour"].value<int>(), p["minute"].value<int>(),
                                                   p["repeat_daily"].value<bool>(), p["label"].value<std::string>());
                if (msg.empty()) {
                    return std::unexpected("無法設定：裝置尚未校時，或鬧鐘已達 10 個上限");
                }
                return msg;
            });

        mcp_server.AddTool("self.alarm.set_timer",
            "倒數計時器：seconds 秒後響鈴（例如 3 分鐘＝180）。label 可空白。Start a countdown timer.",
            PropertyList({
                Property("seconds", kPropertyTypeInteger, 1, 86400),
                Property("label", kPropertyTypeString, std::string(""))
            }), [this](const PropertyList& p) -> ToolResult {
                std::string msg = alarm_->AddTimer(p["seconds"].value<int>(), p["label"].value<std::string>());
                if (msg.empty()) {
                    return std::unexpected("無法設定：裝置尚未校時，或鬧鐘已達 10 個上限");
                }
                return msg;
            });

        mcp_server.AddTool("self.alarm.list",
            "列出目前所有鬧鐘與計時器（含編號）。List alarms and timers.",
            PropertyList(), [this](const PropertyList& p) -> ToolResult {
                return alarm_->List();
            });

        mcp_server.AddTool("self.alarm.cancel",
            "取消鬧鐘或計時器：id 為 self.alarm.list 列出的編號，0 表示全部取消。不知道編號先呼叫 list。",
            PropertyList({
                Property("id", kPropertyTypeInteger, 0, 100000)
            }), [this](const PropertyList& p) -> ToolResult {
                std::string msg = alarm_->Cancel(p["id"].value<int>());
                if (msg.empty()) {
                    return std::unexpected("找不到這個編號的鬧鐘");
                }
                return msg;
            });

        mcp_server.AddTool("self.alarm.stop",
            "停止正在響的鬧鐘或計時器鈴聲。Stop the ringing alarm.",
            PropertyList(), [this](const PropertyList& p) -> ToolResult {
                return alarm_->StopRinging() ? "已停止鈴聲" : "目前沒有鬧鐘在響";
            });

        mcp_server.AddTool("self.weather.get_location",
            "查詢螢幕天氣待機畫面目前顯示的地點與天氣。Get the location shown on the weather standby screen.",
            PropertyList(), [this](const PropertyList& properties) -> ToolResult {
                return weather_standby_->Describe();
            });

        mcp_server.AddTool("self.system.check_update",
            "檢查並安裝韌體更新：裝置會重新開機，開機時向伺服器檢查新版，有就自動更新（約 1 分鐘）。"
            "使用者說「檢查更新」「更新韌體」時呼叫。Reboot to check for and install firmware updates.",
            PropertyList(), [](const PropertyList& properties) -> ToolResult {
                // 先讓 AI 把回覆講完再重開
                xTaskCreate([](void*) {
                    vTaskDelay(pdMS_TO_TICKS(5000));
                    Application::GetInstance().Reboot();
                }, "reboot", 2048, nullptr, 1, nullptr);
                return std::string("好，5 秒後重新開機檢查更新");
            });

        mcp_server.AddTool("self.system.switch_TFT",
            "Switch TFT display mode between normal and inverted colors. This will toggle the IPS mode and reboot the device.",
            PropertyList(), [this](const PropertyList& properties) {
                SwitchTFT();
                return true;
            });
    }
    void SetAecMode(bool enable) {
        AecMode newMode = enable ? kAecOnDeviceSide : kAecOff;
        auto& app = Application::GetInstance();
        app.StopListening();
        app.SetDeviceState(kDeviceStateIdle);
        app.SetAecMode(newMode);
    }
    void SwitchTFT() {
        Settings settings("display", true);
        bool currentIpsMode = settings.GetBool("ips_mode", false);
        settings.SetBool("ips_mode", !currentIpsMode);
        ESP_LOGI(TAG, "IPS mode toggled to %s", !currentIpsMode ? "enabled" : "disabled");
        vTaskDelay(pdMS_TO_TICKS(1000));
        auto& app = Application::GetInstance();
        app.Reboot();
    }

   public:
    YunliaoS3()
        : DualNetworkBoard(ML307_TX_PIN, ML307_RX_PIN, GPIO_NUM_NC, 0),
          boot_button_(BOOT_BUTTON_PIN),
          power_manager_(new PowerManager()) {
        power_manager_->Start5V();
        power_manager_->Initialize();
        InitializeI2c();
        power_manager_->CheckStartup();
        InitializePowerSaveTimer();
        InitializeSpi();
        InitializeSt7789Display();
        alarm_ = new AlarmManager();
        weather_standby_ = new WeatherStandby(
            display_, [this]() { return alarm_->NextText(); }, [this]() { return alarm_->TimerText(); });
        weather_standby_->Start();
        alarm_->Start(display_, [this](const std::string&) {
            power_save_timer_->WakeUp();  // 離開待機畫面、亮螢幕
            GetBacklight()->RestoreBrightness();
        });
        // 原本充電時停用省電計時器（也就不會進待機）；改成一律啟用，充電時只是不關機
        power_manager_->OnChargingStatusDisChanged([](bool is_discharging) {
            ESP_LOGI(TAG, "discharging=%d", is_discharging);
        });
        GetBacklight()->RestoreBrightness();
        while (gpio_get_level(BOOT_BUTTON_PIN) == 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        InitializeButtons();
        Settings settings("aec", false);
        auto& app = Application::GetInstance();
        app.SetAecMode(settings.GetInt("mode",kAecOnDeviceSide) == kAecOnDeviceSide ? kAecOnDeviceSide : kAecOff);
        power_manager_->Start4G();
        if (GetNetworkType() == NetworkType::WIFI) {
            power_manager_->Disable4G();
        }else{
            power_manager_->Enable4G();
        }
        power_manager_->OnBtLinkStatusChanged([this](bool is_connected) {
            auto& app = Application::GetInstance();
            if (is_connected) {
                if (app.GetAecMode() != kAecOff) {
                    SetAecMode(false);
                }
            } else {
                Settings settings("aec", false);
                int storedMode = settings.GetInt("mode", kAecOnDeviceSide);
                if (storedMode != kAecOff && app.GetAecMode() == kAecOff) {
                    SetAecMode(storedMode == kAecOnDeviceSide);
                }
            }
        });
        power_manager_->InitializeBtModul();
        InitializeTools();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Es8388AudioCodec audio_codec(
            codec_i2c_bus_, I2C_NUM_0, AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8388_ADDR, AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN,
                                      DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual bool GetBatteryLevel(int& level, bool& charging,
                                 bool& discharging) override {
        level = power_manager_->GetBatteryLevel();
        charging = power_manager_->IsCharging();
        discharging = power_manager_->IsDischarging();
        return true;
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER) {
            power_save_timer_->WakeUp();
        }
        DualNetworkBoard::SetPowerSaveLevel(level);
    }
};

DECLARE_BOARD(YunliaoS3);
