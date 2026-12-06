// 天氣待機畫面（yunliao-zh-tw 分支）：省電模式時蓋在最上層，顯示時鐘、日期、目前天氣與未來 3 天。
// 資料來自 CONFIG_WEATHER_URL（xiaozhi-server 的 /xiaozhi/weather，CWA 中央氣象署），每 15 分鐘更新。
#pragma once

#include <lvgl.h>

#include <functional>
#include <mutex>
#include <string>
#include <vector>

class Display;

struct WeatherDay {
    std::string date, wx, min, max, pop;  // date: YYYY-MM-DD；數值為空字串表示無資料
};

struct WeatherData {
    bool valid = false;
    std::string county, wx, temp, feel, hum, pop;
    std::vector<WeatherDay> days;
};

class WeatherStandby {
public:
    // next_alarm：下一個鬧鐘（例如「07:00」）；timer_text：計時器倒數。沒有都回空字串
    WeatherStandby(Display* display, std::function<std::string()> next_alarm,
                   std::function<std::string()> timer_text);
    void Start();  // 啟動背景更新（URL 空白時不啟動，只顯示時鐘）
    void Show();
    void Hide();

    // 語音（MCP）改地點：用新縣市立即抓一次，成功才存 NVS 並更新畫面。message 回給 AI 轉述。
    bool SetCounty(const std::string& county, std::string& message);
    std::string Describe();  // 目前地點與天氣摘要

    // 解析 /xiaozhi/weather 的 JSON；格式不符回 false
    static bool Parse(const std::string& body, WeatherData& out);
    // CWA 天氣描述 → Material Symbols 圖示（UTF-8）與顏色
    static const char* Icon(const std::string& wx, bool night, uint32_t* color);
    static constexpr int kRainThreshold = 60;  // 未來 3 小時降雨機率達此值顯示提醒

private:
    Display* display_;
    std::function<std::string()> next_alarm_;
    std::function<std::string()> timer_text_;
    std::string rain_text_;  // 降雨橫幅文字（空＝不顯示），Render 時算好
    bool rain_alerted_ = false;  // 降雨提醒只在跨過門檻時跳一次
    std::mutex mutex_;
    WeatherData data_;
    std::string location_;  // 使用者設定的縣市（NVS weather/county）；空白＝CONFIG_WEATHER_URL 原樣
    bool visible_ = false;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* clock_ = nullptr;
    lv_obj_t* date_ = nullptr;
    lv_obj_t* county_ = nullptr;
    lv_obj_t* temp_ = nullptr;
    lv_obj_t* detail_ = nullptr;
    lv_obj_t* icon_ = nullptr;
    lv_obj_t* rain_ = nullptr;        // 狀態列：計時器倒數優先，否則降雨提醒
    lv_obj_t* alarm_icon_ = nullptr;
    lv_obj_t* alarm_ = nullptr;
    lv_obj_t* day_labels_[3] = {};
    lv_obj_t* day_icons_[3] = {};
    lv_obj_t* day_temps_[3] = {};
    lv_timer_t* clock_timer_ = nullptr;

    void Build();          // 需持有 LVGL 鎖
    void Render();         // 需持有 LVGL 鎖
    void RenderClock();    // 需持有 LVGL 鎖
    void RenderTick();     // 每秒：時鐘、鬧鐘、計時器倒數／降雨列；需持有 LVGL 鎖
    std::string Url();     // 需持有 mutex_
    void CheckRain(const WeatherData& d);
    bool Fetch(const std::string& url, WeatherData& out, int& status, std::string& body);
    static void FetchTask(void* arg);
};
