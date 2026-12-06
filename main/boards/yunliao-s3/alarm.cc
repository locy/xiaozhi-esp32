#include "alarm.h"

#include <cJSON.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstdio>

#include "application.h"
#include "assets/lang_config.h"
#include "board.h"
#include "display.h"
#include "lvgl_theme.h"
#include "settings.h"

#define TAG "Alarm"

LV_FONT_DECLARE(font_alarm_96);  // font_alarm_96.c：Material Symbols「alarm」單一 glyph，參數見檔頭
#define ICON_ALARM "\xEE\xA1\x95"  // e855

static constexpr int kRingSeconds = 60;
static constexpr int kMaxItems = 10;

static bool TimeSynced(time_t now) {
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    return tm_now.tm_year + 1900 >= 2025;
}

static std::string Hhmm(time_t t) {
    struct tm tm_t;
    localtime_r(&t, &tm_t);
    char buf[8];
    strftime(buf, sizeof(buf), "%H:%M", &tm_t);
    return buf;
}

AlarmManager::AlarmManager() {
    Settings settings("alarm", false);
    std::string json = settings.GetString("list");
    cJSON* root = cJSON_Parse(json.c_str());
    cJSON* item;
    cJSON_ArrayForEach(item, root) {
        AlarmItem a;
        a.id = cJSON_GetObjectItem(item, "id") ? cJSON_GetObjectItem(item, "id")->valueint : 0;
        cJSON* at = cJSON_GetObjectItem(item, "at");
        a.at = cJSON_IsNumber(at) ? static_cast<time_t>(at->valuedouble) : 0;
        a.daily = cJSON_IsTrue(cJSON_GetObjectItem(item, "daily"));
        a.timer = cJSON_IsTrue(cJSON_GetObjectItem(item, "timer"));
        cJSON* label = cJSON_GetObjectItem(item, "label");
        a.label = cJSON_IsString(label) ? label->valuestring : "";
        if (a.id > 0 && a.at > 0) {
            items_.push_back(a);
            next_id_ = std::max(next_id_, a.id + 1);
        }
    }
    cJSON_Delete(root);
    ESP_LOGI(TAG, "loaded %d alarms", static_cast<int>(items_.size()));
}

void AlarmManager::Save() {
    cJSON* root = cJSON_CreateArray();
    for (const auto& a : items_) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "id", a.id);
        cJSON_AddNumberToObject(item, "at", static_cast<double>(a.at));
        cJSON_AddBoolToObject(item, "daily", a.daily);
        cJSON_AddBoolToObject(item, "timer", a.timer);
        cJSON_AddStringToObject(item, "label", a.label.c_str());
        cJSON_AddItemToArray(root, item);
    }
    char* json = cJSON_PrintUnformatted(root);
    Settings settings("alarm", true);
    settings.SetString("list", json ? json : "[]");
    cJSON_free(json);
    cJSON_Delete(root);
}

time_t AlarmManager::NextOccurrence(time_t now, int hour, int minute) {
    struct tm tm_t;
    localtime_r(&now, &tm_t);
    tm_t.tm_hour = hour;
    tm_t.tm_min = minute;
    tm_t.tm_sec = 0;
    time_t at = mktime(&tm_t);
    if (at <= now) {
        tm_t.tm_mday += 1;
        at = mktime(&tm_t);
    }
    return at;
}

std::string AlarmManager::AddAlarm(int hour, int minute, bool daily, const std::string& label) {
    time_t now = time(nullptr);
    if (!TimeSynced(now)) {
        return "";
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(items_.size()) >= kMaxItems) {
        return "";
    }
    AlarmItem a{next_id_++, NextOccurrence(now, hour, minute), daily, false, label};
    items_.push_back(a);
    Save();
    char buf[160];
    snprintf(buf, sizeof(buf), "已設定鬧鐘 %d：%s%s%s%s", a.id, daily ? "每天 " : "", Hhmm(a.at).c_str(),
             label.empty() ? "" : "，", label.c_str());
    return buf;
}

std::string AlarmManager::AddTimer(int seconds, const std::string& label) {
    time_t now = time(nullptr);
    if (!TimeSynced(now)) {
        return "";
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(items_.size()) >= kMaxItems) {
        return "";
    }
    AlarmItem a{next_id_++, now + seconds, false, true, label.empty() ? "計時結束" : label};
    items_.push_back(a);
    Save();
    char buf[160];
    snprintf(buf, sizeof(buf), "已開始計時 %d 分 %d 秒（編號 %d），%s 響", seconds / 60, seconds % 60, a.id,
             Hhmm(a.at).c_str());
    return buf;
}

std::string AlarmManager::List() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (items_.empty()) {
        return "目前沒有鬧鐘或計時器";
    }
    auto sorted = items_;
    std::sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.at < b.at; });
    std::string out;
    for (const auto& a : sorted) {
        char buf[160];
        snprintf(buf, sizeof(buf), "編號 %d：%s%s %s\n", a.id, a.daily ? "每天 " : "", Hhmm(a.at).c_str(),
                 a.label.c_str());
        out += buf;
    }
    return out;
}

std::string AlarmManager::Cancel(int id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id == 0) {
        items_.clear();
        Save();
        return "已取消全部鬧鐘與計時器";
    }
    auto it = std::find_if(items_.begin(), items_.end(), [id](auto& a) { return a.id == id; });
    if (it == items_.end()) {
        return "";
    }
    items_.erase(it);
    Save();
    return "已取消編號 " + std::to_string(id);
}

std::string AlarmManager::NextText() {
    std::lock_guard<std::mutex> lock(mutex_);
    const AlarmItem* next = nullptr;
    for (const auto& a : items_) {
        if (!a.timer && (next == nullptr || a.at < next->at)) {
            next = &a;
        }
    }
    return next ? Hhmm(next->at) : "";
}

std::string AlarmManager::TimerText() {
    std::lock_guard<std::mutex> lock(mutex_);
    const AlarmItem* next = nullptr;
    for (const auto& a : items_) {
        if (a.timer && (next == nullptr || a.at < next->at)) {
            next = &a;
        }
    }
    if (next == nullptr) {
        return "";
    }
    long left = std::max<long>(0, static_cast<long>(next->at - time(nullptr)));
    char buf[96];
    if (left >= 3600) {
        snprintf(buf, sizeof(buf), "計時 %ld:%02ld:%02ld", left / 3600, left / 60 % 60, left % 60);
    } else {
        snprintf(buf, sizeof(buf), "計時 %02ld:%02ld", left / 60, left % 60);
    }
    std::string out = buf;
    if (next->label != "計時結束") {
        out += " " + next->label;
    }
    return out;
}

// 閒置時把一般畫面狀態列的「待命」換成倒數；沒有計時器就還原
void AlarmManager::UpdateStatusBar() {
    auto& app = Application::GetInstance();
    if (ringing_ || app.GetDeviceState() != kDeviceStateIdle) {
        status_shown_ = false;  // 對話中狀態列歸 Application 管
        return;
    }
    std::string text = TimerText();
    if (text.empty() && !status_shown_) {
        return;
    }
    status_shown_ = !text.empty();
    app.Schedule([text]() {
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() == kDeviceStateIdle) {
            Board::GetInstance().GetDisplay()->SetStatus(text.empty() ? Lang::Strings::STANDBY : text.c_str());
        }
    });
}

bool AlarmManager::StopRinging() {
    bool was = ringing_;
    ringing_ = false;
    return was;
}

static void Wiggle(void* obj, int32_t v) {
    lv_obj_set_style_transform_rotation(static_cast<lv_obj_t*>(obj), v, 0);
}

void AlarmManager::ShowRingScreen(const std::string& label) {
    DisplayLockGuard lock(display_);
    auto theme = static_cast<LvglTheme*>(display_->GetTheme());
    const lv_font_t* text = theme->text_font()->font();

    ring_screen_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(ring_screen_);
    lv_obj_set_size(ring_screen_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(ring_screen_, lv_color_hex(0x1A1A2E), 0);
    lv_obj_set_style_bg_opa(ring_screen_, LV_OPA_COVER, 0);
    lv_obj_remove_flag(ring_screen_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* icon = lv_label_create(ring_screen_);
    lv_obj_set_style_text_font(icon, &font_alarm_96, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(0xFFB74D), 0);
    lv_label_set_text(icon, ICON_ALARM);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -36);
    lv_obj_update_layout(icon);
    // 以圖示中心為軸左右搖擺 ±15°
    lv_obj_set_style_transform_pivot_x(icon, lv_obj_get_width(icon) / 2, 0);
    lv_obj_set_style_transform_pivot_y(icon, lv_obj_get_height(icon) / 2, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, icon);
    lv_anim_set_exec_cb(&a, Wiggle);
    lv_anim_set_values(&a, -150, 150);  // 0.1° 單位
    lv_anim_set_duration(&a, 90);
    lv_anim_set_reverse_duration(&a, 90);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);

    lv_obj_t* title = lv_label_create(ring_screen_);
    lv_obj_set_style_text_font(title, text, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_label_set_text(title, label.empty() ? "鬧鐘時間到" : label.c_str());
    lv_obj_align(title, LV_ALIGN_CENTER, 0, 44);

    lv_obj_t* hint = lv_label_create(ring_screen_);
    lv_obj_set_style_text_font(hint, text, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x9AA0A6), 0);
    lv_label_set_text(hint, "按一下按鍵停止");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -12);
}

void AlarmManager::HideRingScreen() {
    DisplayLockGuard lock(display_);
    if (ring_screen_ != nullptr) {
        lv_obj_delete(ring_screen_);  // 會一併刪除子物件與其動畫
        ring_screen_ = nullptr;
    }
}

void AlarmManager::Ring(const std::string& label) {
    ESP_LOGI(TAG, "ring: %s", label.c_str());
    auto& app = Application::GetInstance();
    ringing_ = true;
    if (on_ring_) {
        on_ring_(label);  // 先離開待機畫面，響鈴畫面才會在最上層
    }
    if (display_ != nullptr) {
        ShowRingScreen(label);
    }
    std::string text = label.empty() ? "鬧鐘時間到" : label;
    app.Schedule([text]() {
        Application::GetInstance().Alert("鬧鐘", text.c_str(), "neutral", Lang::Sounds::OGG_POPUP);
    });
    for (int i = 0; i < kRingSeconds * 2 / 3 && ringing_; i++) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        // 使用者開始對話（喚醒詞或按鍵）就停
        if (app.GetDeviceState() != kDeviceStateIdle) {
            break;
        }
        app.PlaySound(Lang::Sounds::OGG_POPUP);
    }
    ringing_ = false;
    if (display_ != nullptr) {
        HideRingScreen();
    }
    app.Schedule([]() { Application::GetInstance().DismissAlert(); });
}

void AlarmManager::Task(void* arg) {
    auto self = static_cast<AlarmManager*>(arg);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        time_t now = time(nullptr);
        if (!TimeSynced(now)) {
            continue;
        }
        std::string label;
        bool fire = false;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            for (auto it = self->items_.begin(); it != self->items_.end();) {
                if (it->at > now) {
                    ++it;
                    continue;
                }
                changed = true;
                // 關機期間錯過超過 2 分鐘的不補響
                if (now - it->at < 120 && !fire) {
                    fire = true;
                    label = it->label;
                }
                if (it->daily) {
                    while (it->at <= now) {
                        it->at += 24 * 3600;
                    }
                    ++it;
                } else {
                    it = self->items_.erase(it);
                }
            }
            if (changed) {
                self->Save();
            }
        }
        if (fire) {
            self->Ring(label);
        }
        self->UpdateStatusBar();
    }
}

void AlarmManager::Start(Display* display, RingCallback on_ring) {
    display_ = display;
    on_ring_ = std::move(on_ring);
    xTaskCreate(Task, "alarm", 4096, this, 3, nullptr);
}
