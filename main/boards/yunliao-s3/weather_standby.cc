#include "weather_standby.h"

#include <cJSON.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>
#include <ctime>

#include "board.h"
#include "display.h"
#include "lvgl_theme.h"
#include "settings.h"

#define TAG "WeatherStandby"

LV_FONT_DECLARE(lv_font_montserrat_48);

static constexpr int kRefreshOkMs = 15 * 60 * 1000;
static constexpr int kRefreshRetryMs = 60 * 1000;
static const char* const kWeekday[] = {"日", "一", "二", "三", "四", "五", "六"};

WeatherStandby::WeatherStandby(Display* display) : display_(display) {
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
            ESP_LOGI(TAG, "%s %s %s°C", fresh.county.c_str(), fresh.wx.c_str(), fresh.temp.c_str());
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

    temp_ = MakeLabel(root_, &lv_font_montserrat_48, white);
    lv_obj_align(temp_, LV_ALIGN_TOP_RIGHT, -26, 26);
    lv_obj_t* unit = MakeLabel(root_, text, white);
    lv_label_set_text(unit, "°C");
    lv_obj_align(unit, LV_ALIGN_TOP_RIGHT, 0, 36);

    detail_ = MakeLabel(root_, text, white);
    lv_obj_set_width(detail_, LV_PCT(100));
    lv_label_set_long_mode(detail_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(detail_, LV_ALIGN_TOP_LEFT, 0, 88);

    // 未來 3 天：三欄
    for (int i = 0; i < 3; i++) {
        day_labels_[i] = MakeLabel(root_, text, white);
        lv_obj_set_width(day_labels_[i], LV_PCT(32));
        lv_obj_set_style_text_align(day_labels_[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(day_labels_[i], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(day_labels_[i], LV_ALIGN_BOTTOM_LEFT, 0, 0);
        lv_obj_set_x(day_labels_[i], lv_pct(34 * i));
    }

    clock_timer_ = lv_timer_create([](lv_timer_t* t) {
        static_cast<WeatherStandby*>(lv_timer_get_user_data(t))->RenderClock();
    }, 10000, this);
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

// 「多雲時晴/多雲」只取前段，太長的天氣描述在小欄位放不下
static std::string ShortWx(const std::string& wx) {
    return wx.substr(0, wx.find('/'));
}

void WeatherStandby::Render() {
    RenderClock();
    WeatherData d;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        d = data_;
    }
    if (!d.valid) {
        lv_label_set_text(county_, "");
        lv_label_set_text(temp_, "--");
        lv_label_set_text(detail_, "天氣更新中");
        for (auto label : day_labels_) {
            lv_label_set_text(label, "");
        }
        return;
    }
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
        // ponytail: 未來幾天只放天氣與高低溫（欄寬約 98px）；降雨機率要放就得改兩欄或縮字
        std::string text = std::string("週") + kWeekday[tm_day.tm_wday] + "\n" + ShortWx(day.wx) + "\n" +
                           day.min + "-" + day.max + "°";
        lv_label_set_text(day_labels_[shown++], text.c_str());
    }
    for (; shown < 3; shown++) {
        lv_label_set_text(day_labels_[shown], "");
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
