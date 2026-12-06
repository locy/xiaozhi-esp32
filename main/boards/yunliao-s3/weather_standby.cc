#include "weather_standby.h"

#include <cJSON.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>
#include <ctime>

#include "application.h"
#include "assets/lang_config.h"
#include "board.h"
#include "display.h"
#include "lvgl_theme.h"
#include "settings.h"

#define TAG "WeatherStandby"

LV_FONT_DECLARE(lv_font_montserrat_48);
LV_FONT_DECLARE(font_weather_48);  // font_weather_*.c：Material Symbols Rounded 子集，lv_font_conv 參數見各檔檔頭 Opts
LV_FONT_DECLARE(font_weather_24);

// Material Symbols codepoint（UTF-8）
#define ICON_SUNNY "\xEE\xA0\x9A"                // e81a
#define ICON_CLEAR_NIGHT "\xEF\x85\x99"          // f159 bedtime
#define ICON_PARTLY_DAY "\xEF\x85\xB2"           // f172
#define ICON_PARTLY_NIGHT "\xEF\x85\xB4"         // f174
#define ICON_CLOUD "\xEF\x85\x9C"                // f15c
#define ICON_RAINY "\xEF\x85\xB6"                // f176
#define ICON_THUNDER "\xEE\xAF\x9B"              // ebdb
#define ICON_FOGGY "\xEE\xA0\x98"                // e818
#define ICON_SNOWY "\xEE\x8B\x8D"                // e2cd
#define ICON_ALARM "\xEE\xA1\x95"                // e855

static constexpr int kRefreshOkMs = 15 * 60 * 1000;
static constexpr int kRefreshRetryMs = 60 * 1000;
static const char* const kWeekday[] = {"日", "一", "二", "三", "四", "五", "六"};

const char* WeatherStandby::Icon(const std::string& wx, bool night, uint32_t* color) {
    auto has = [&wx](const char* s) { return wx.find(s) != std::string::npos; };
    // 先看最嚴重的現象：「多雲短暫陣雨或雷雨」要顯示雷雨
    if (has("雷")) { *color = 0xFFD54F; return ICON_THUNDER; }
    if (has("雪")) { *color = 0xE0F7FA; return ICON_SNOWY; }
    if (has("雨")) { *color = 0x4FC3F7; return ICON_RAINY; }
    if (has("霧")) { *color = 0xB0BEC5; return ICON_FOGGY; }
    if (has("晴") && has("雲")) { *color = 0xFFCA28; return night ? ICON_PARTLY_NIGHT : ICON_PARTLY_DAY; }
    if (has("晴")) { *color = night ? 0xFFF59D : 0xFFB300; return night ? ICON_CLEAR_NIGHT : ICON_SUNNY; }
    if (has("多雲")) { *color = 0xCFD8DC; return night ? ICON_PARTLY_NIGHT : ICON_PARTLY_DAY; }
    *color = 0xB0BEC5;  // 陰天與其他
    return ICON_CLOUD;
}

WeatherStandby::WeatherStandby(Display* display, std::function<std::string()> next_alarm,
                               std::function<std::string()> timer_text)
    : display_(display), next_alarm_(std::move(next_alarm)), timer_text_(std::move(timer_text)) {
    Settings settings("weather", false);
    location_ = settings.GetString("county");
}

static std::string UrlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}

std::string WeatherStandby::Url() {
    std::string base = CONFIG_WEATHER_URL;
    if (location_.empty()) {
        return base;
    }
    return base.substr(0, base.find('?')) + "?county=" + UrlEncode(location_);
}

static std::string Str(cJSON* obj, const char* key) {
    cJSON* v = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

bool WeatherStandby::Parse(const std::string& body, WeatherData& out) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        return false;
    }
    cJSON* now = cJSON_GetObjectItem(root, "now");
    cJSON* days = cJSON_GetObjectItem(root, "days");
    bool ok = cJSON_IsObject(now) && cJSON_IsArray(days);
    if (ok) {
        out.county = Str(root, "county");
        out.wx = Str(now, "wx");
        out.temp = Str(now, "temp");
        out.feel = Str(now, "feel");
        out.hum = Str(now, "hum");
        out.pop = Str(now, "pop");
        out.days.clear();
        cJSON* d;
        cJSON_ArrayForEach(d, days) {
            out.days.push_back({Str(d, "date"), Str(d, "wx"), Str(d, "min"), Str(d, "max"), Str(d, "pop")});
        }
        out.valid = true;
    }
    cJSON_Delete(root);
    return ok;
}

bool WeatherStandby::Fetch(const std::string& url, WeatherData& out, int& status_out, std::string& body) {
    status_out = -1;
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        return false;
    }
    http->SetTimeout(10000);
    if (!http->Open("GET", url)) {
        ESP_LOGW(TAG, "open failed");
        return false;
    }
    auto status = http->GetStatusCode();
    body = http->ReadAll();
    http->Close();
    status_out = status ? *status : -1;
    if (!status || *status != 200) {
        ESP_LOGW(TAG, "http status %d", status ? *status : -1);
        return false;
    }
    if (!Parse(body, out)) {
        ESP_LOGW(TAG, "parse failed");
        return false;
    }
    return true;
}

void WeatherStandby::CheckRain(const WeatherData& d) {
    bool rain = !d.pop.empty() && atoi(d.pop.c_str()) >= kRainThreshold;
    if (!rain) {
        rain_alerted_ = false;
        return;
    }
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    // ponytail: 夜間（22–7 點）不出聲，門檻與時段寫死；要可調再做成 MCP 設定
    if (rain_alerted_ || tm_now.tm_hour < 7 || tm_now.tm_hour >= 22) {
        return;
    }
    rain_alerted_ = true;
    std::string msg = d.county + "未來 3 小時降雨機率 " + d.pop + "%，出門記得帶傘";
    ESP_LOGI(TAG, "rain alert: %s", msg.c_str());
    auto& app = Application::GetInstance();
    app.Schedule([msg]() {
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() == kDeviceStateIdle) {
            app.Alert("降雨提醒", msg.c_str(), "neutral", Lang::Sounds::OGG_POPUP);
        }
    });
}

void WeatherStandby::FetchTask(void* arg) {
    auto self = static_cast<WeatherStandby*>(arg);
    vTaskDelay(pdMS_TO_TICKS(15000));  // 開機先讓網路與啟用流程跑完
    for (;;) {
        WeatherData fresh;
        std::string url, body;
        int status;
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            url = self->Url();
        }
        bool ok = self->Fetch(url, fresh, status, body);
        if (ok) {
            ESP_LOGI(TAG, "%s %s %s°C pop=%s", fresh.county.c_str(), fresh.wx.c_str(), fresh.temp.c_str(),
                     fresh.pop.c_str());
            self->CheckRain(fresh);
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->data_ = std::move(fresh);
        }
        if (ok && self->visible_) {
            DisplayLockGuard lock(self->display_);
            self->Render();
        }
        vTaskDelay(pdMS_TO_TICKS(ok ? kRefreshOkMs : kRefreshRetryMs));
    }
}

// server 錯誤格式 {"success":false,"error":{"message":"..."}}
static std::string ErrorMessage(const std::string& body) {
    std::string msg;
    cJSON* root = cJSON_Parse(body.c_str());
    cJSON* err = root ? cJSON_GetObjectItem(root, "error") : nullptr;
    cJSON* m = err ? cJSON_GetObjectItem(err, "message") : nullptr;
    if (cJSON_IsString(m)) {
        msg = m->valuestring;
    }
    cJSON_Delete(root);
    return msg;
}

bool WeatherStandby::SetCounty(const std::string& county, std::string& message) {
    if (CONFIG_WEATHER_URL[0] == '\0') {
        message = "這台裝置沒有設定天氣資料來源（CONFIG_WEATHER_URL）";
        return false;
    }
    std::string url;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string saved = location_;
        location_ = county;
        url = Url();
        location_ = saved;
    }
    WeatherData fresh;
    int status;
    std::string body;
    if (!Fetch(url, fresh, status, body)) {
        std::string reason = ErrorMessage(body);
        message = status == 422 ? "查不到這個地點，只支援臺灣縣市（例如臺中市、高雄市）"
                                : "天氣伺服器暫時連不上" + (reason.empty() ? "" : "：" + reason);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        location_ = fresh.county;  // 存正規化後的名稱（台中→臺中市）
        data_ = fresh;
    }
    Settings settings("weather", true);
    settings.SetString("county", fresh.county);
    if (visible_) {
        DisplayLockGuard lock(display_);
        Render();
    }
    ESP_LOGI(TAG, "county set to %s", fresh.county.c_str());
    message = "待機畫面天氣地點已改為" + fresh.county + "，目前" + fresh.wx + "，" + fresh.temp + "°C";
    return true;
}

std::string WeatherStandby::Describe() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!data_.valid) {
        return location_.empty() ? "天氣資料尚未取得" : "待機畫面天氣地點：" + location_ + "（資料尚未取得）";
    }
    return "待機畫面天氣地點：" + data_.county + "，目前" + data_.wx + "，" + data_.temp + "°C，體感" +
           data_.feel + "°C，濕度" + data_.hum + "%";
}

void WeatherStandby::Start() {
    if (CONFIG_WEATHER_URL[0] == '\0') {
        ESP_LOGI(TAG, "CONFIG_WEATHER_URL empty, clock only");
        return;
    }
    xTaskCreate(FetchTask, "weather", 6144, this, 2, nullptr);
}

static lv_obj_t* MakeLabel(lv_obj_t* parent, const lv_font_t* font, lv_color_t color) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, "");
    return label;
}

void WeatherStandby::Build() {
    auto theme = static_cast<LvglTheme*>(display_->GetTheme());
    const lv_font_t* text = theme->text_font()->font();
    const lv_color_t white = lv_color_white();
    const lv_color_t grey = lv_color_hex(0x9AA0A6);

    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(root_, 12, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);

    date_ = MakeLabel(root_, text, grey);
    lv_obj_align(date_, LV_ALIGN_TOP_LEFT, 0, 0);
    county_ = MakeLabel(root_, text, grey);
    lv_obj_align(county_, LV_ALIGN_TOP_RIGHT, 0, 0);

    clock_ = MakeLabel(root_, &lv_font_montserrat_48, white);
    lv_obj_align(clock_, LV_ALIGN_TOP_LEFT, 0, 26);

    // 下一個鬧鐘：頂列中間
    alarm_icon_ = MakeLabel(root_, &font_weather_24, white);
    lv_label_set_text(alarm_icon_, ICON_ALARM);
    lv_obj_align(alarm_icon_, LV_ALIGN_TOP_MID, -10, -2);
    alarm_ = MakeLabel(root_, text, white);
    lv_obj_align(alarm_, LV_ALIGN_TOP_MID, 34, 0);

    icon_ = MakeLabel(root_, &font_weather_48, white);
    lv_obj_align(icon_, LV_ALIGN_TOP_LEFT, 140, 26);

    temp_ = MakeLabel(root_, &lv_font_montserrat_48, white);
    lv_obj_align(temp_, LV_ALIGN_TOP_RIGHT, -26, 26);
    lv_obj_t* unit = MakeLabel(root_, text, white);
    lv_label_set_text(unit, "°C");
    lv_obj_align(unit, LV_ALIGN_TOP_RIGHT, 0, 36);

    detail_ = MakeLabel(root_, text, white);
    lv_obj_set_width(detail_, LV_PCT(100));
    lv_label_set_long_mode(detail_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(detail_, LV_ALIGN_TOP_LEFT, 0, 88);

    // 降雨提醒橫幅（平常隱藏）
    rain_ = MakeLabel(root_, text, lv_color_hex(0x4FC3F7));
    lv_obj_set_width(rain_, LV_PCT(100));
    lv_label_set_long_mode(rain_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(rain_, LV_ALIGN_TOP_LEFT, 0, 114);

    // 未來 3 天：三欄，每欄「週一／圖示／高低溫」
    for (int i = 0; i < 3; i++) {
        lv_obj_t* col = lv_obj_create(root_);
        lv_obj_remove_style_all(col);
        lv_obj_set_size(col, LV_PCT(33), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_align(col, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        lv_obj_set_x(col, lv_pct(33 * i));
        day_labels_[i] = MakeLabel(col, text, grey);
        day_icons_[i] = MakeLabel(col, &font_weather_24, white);
        day_temps_[i] = MakeLabel(col, text, white);
    }

    clock_timer_ = lv_timer_create([](lv_timer_t* t) {
        static_cast<WeatherStandby*>(lv_timer_get_user_data(t))->RenderTick();
    }, 1000, this);
    lv_timer_pause(clock_timer_);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
}

void WeatherStandby::RenderClock() {
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    if (tm_now.tm_year + 1900 < 2025) {  // 尚未從 server 校時
        lv_label_set_text(clock_, "--:--");
        lv_label_set_text(date_, "");
        return;
    }
    char buf[48];
    strftime(buf, sizeof(buf), "%H:%M", &tm_now);
    lv_label_set_text(clock_, buf);
    snprintf(buf, sizeof(buf), "%d月%d日 週%s", tm_now.tm_mon + 1, tm_now.tm_mday, kWeekday[tm_now.tm_wday]);
    lv_label_set_text(date_, buf);
}

void WeatherStandby::RenderTick() {
    RenderClock();
    std::string alarm = next_alarm_ ? next_alarm_() : "";
    lv_label_set_text(alarm_, alarm.c_str());
    if (alarm.empty()) {
        lv_obj_add_flag(alarm_icon_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(alarm_icon_, LV_OBJ_FLAG_HIDDEN);
    }
    std::string timer = timer_text_ ? timer_text_() : "";
    if (!timer.empty()) {
        lv_obj_set_style_text_color(rain_, lv_color_hex(0xFFB74D), 0);
        lv_label_set_text(rain_, timer.c_str());
        lv_obj_remove_flag(rain_, LV_OBJ_FLAG_HIDDEN);
    } else if (!rain_text_.empty()) {
        lv_obj_set_style_text_color(rain_, lv_color_hex(0x4FC3F7), 0);
        lv_label_set_text(rain_, rain_text_.c_str());
        lv_obj_remove_flag(rain_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(rain_, LV_OBJ_FLAG_HIDDEN);
    }
}

void WeatherStandby::Render() {
    WeatherData d;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        d = data_;
    }
    if (!d.valid) {
        rain_text_.clear();
        RenderTick();
        lv_label_set_text(county_, "");
        lv_label_set_text(temp_, "--");
        lv_label_set_text(icon_, "");
        lv_label_set_text(detail_, "天氣更新中");
        for (int i = 0; i < 3; i++) {
            lv_label_set_text(day_labels_[i], "");
            lv_label_set_text(day_icons_[i], "");
            lv_label_set_text(day_temps_[i], "");
        }
        return;
    }
    time_t now_t = time(nullptr);
    struct tm tm_n;
    localtime_r(&now_t, &tm_n);
    uint32_t color;
    lv_label_set_text(icon_, Icon(d.wx, tm_n.tm_hour >= 18 || tm_n.tm_hour < 6, &color));
    lv_obj_set_style_text_color(icon_, lv_color_hex(color), 0);
    rain_text_ = !d.pop.empty() && atoi(d.pop.c_str()) >= kRainThreshold
                     ? "未來 3 小時降雨 " + d.pop + "%，記得帶傘"
                     : "";
    RenderTick();
    lv_label_set_text(county_, d.county.c_str());
    lv_label_set_text(temp_, d.temp.empty() ? "--" : d.temp.c_str());
    std::string detail = d.wx + "  體感 " + d.feel + "°  濕度 " + d.hum + "%";
    if (!d.pop.empty()) {
        detail += "  降雨 " + d.pop + "%";
    }
    lv_label_set_text(detail_, detail.c_str());

    // 跳過今天，取接下來 3 天
    char today[11];
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    strftime(today, sizeof(today), "%Y-%m-%d", &tm_now);
    int shown = 0;
    for (const auto& day : d.days) {
        if (shown >= 3 || day.date <= today) {
            continue;
        }
        struct tm tm_day = {};
        int y = 0, m = 0, dd = 0;
        if (sscanf(day.date.c_str(), "%d-%d-%d", &y, &m, &dd) != 3) {
            continue;
        }
        tm_day.tm_year = y - 1900;
        tm_day.tm_mon = m - 1;
        tm_day.tm_mday = dd;
        tm_day.tm_hour = 12;
        mktime(&tm_day);  // 算出 tm_wday
        std::string name = std::string("週") + kWeekday[tm_day.tm_wday];
        lv_label_set_text(day_labels_[shown], name.c_str());
        uint32_t day_color;
        lv_label_set_text(day_icons_[shown], Icon(day.wx, false, &day_color));
        lv_obj_set_style_text_color(day_icons_[shown], lv_color_hex(day_color), 0);
        std::string range = day.min + "-" + day.max + "°";
        if (!day.pop.empty() && atoi(day.pop.c_str()) >= 30) {
            range += " " + day.pop + "%";
        }
        lv_label_set_text(day_temps_[shown], range.c_str());
        shown++;
    }
    for (; shown < 3; shown++) {
        lv_label_set_text(day_labels_[shown], "");
        lv_label_set_text(day_icons_[shown], "");
        lv_label_set_text(day_temps_[shown], "");
    }
}

void WeatherStandby::Show() {
    DisplayLockGuard lock(display_);
    if (root_ == nullptr) {
        Build();
    }
    visible_ = true;
    Render();
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    lv_timer_resume(clock_timer_);
}

void WeatherStandby::Hide() {
    DisplayLockGuard lock(display_);
    visible_ = false;
    if (root_ != nullptr) {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
        lv_timer_pause(clock_timer_);
    }
}
