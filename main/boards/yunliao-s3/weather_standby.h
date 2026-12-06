// 天氣待機畫面（yunliao-zh-tw 分支）：省電模式時蓋在最上層，顯示時鐘、日期、目前天氣與未來 3 天。
// 資料來自 CONFIG_WEATHER_URL（xiaozhi-server 的 /xiaozhi/weather，CWA 中央氣象署），每 15 分鐘更新。
#pragma once

#include <lvgl.h>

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
    explicit WeatherStandby(Display* display);
    void Start();  // 啟動背景更新（URL 空白時不啟動，只顯示時鐘）
    void Show();
    void Hide();

    // 解析 /xiaozhi/weather 的 JSON；格式不符回 false
    static bool Parse(const std::string& body, WeatherData& out);

private:
    Display* display_;
    std::mutex mutex_;
    WeatherData data_;
    bool visible_ = false;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* clock_ = nullptr;
    lv_obj_t* date_ = nullptr;
    lv_obj_t* county_ = nullptr;
    lv_obj_t* temp_ = nullptr;
    lv_obj_t* detail_ = nullptr;
    lv_obj_t* day_labels_[3] = {};
    lv_timer_t* clock_timer_ = nullptr;

    void Build();          // 需持有 LVGL 鎖
    void Render();         // 需持有 LVGL 鎖
    void RenderClock();    // 需持有 LVGL 鎖
    bool Fetch(WeatherData& out);
    static void FetchTask(void* arg);
};
