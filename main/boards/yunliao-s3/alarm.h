// 鬧鐘與計時器（yunliao-zh-tw 分支）：語音經 MCP 設定，存 NVS（alarm/list），每秒比對系統時間。
// 時間來自 server 校時；尚未校時前不觸發。響鈴 60 秒，按鍵、喚醒對話或 self.alarm.stop 可停止。
#pragma once

#include <ctime>
#include <functional>
#include <lvgl.h>
#include <mutex>
#include <string>
#include <vector>

class Display;

struct AlarmItem {
    int id = 0;
    time_t at = 0;       // 下次觸發時間
    bool daily = false;  // 每天重複
    bool timer = false;  // 倒數計時器（畫面顯示倒數）
    std::string label;
};

class AlarmManager {
public:
    using RingCallback = std::function<void(const std::string& label)>;

    AlarmManager();
    void Start(Display* display, RingCallback on_ring);

    // hour:minute 的下一次出現；回傳給 AI 轉述的訊息
    std::string AddAlarm(int hour, int minute, bool daily, const std::string& label);
    std::string AddTimer(int seconds, const std::string& label);
    std::string List();
    std::string Cancel(int id);  // id=0 取消全部
    std::string NextText();      // 下一個鬧鐘（不含計時器），例如「07:00」；沒有回空字串
    std::string TimerText();     // 最近的計時器倒數，例如「計時 02:35 煮麵」；沒有回空字串
    bool StopRinging();          // 有在響才回 true
    bool IsRinging() const { return ringing_; }

    // 下一次 hour:minute（不含現在這一分鐘之前）
    static time_t NextOccurrence(time_t now, int hour, int minute);

private:
    std::mutex mutex_;
    std::vector<AlarmItem> items_;
    int next_id_ = 1;
    volatile bool ringing_ = false;
    bool status_shown_ = false;  // 一般畫面狀態列正顯示倒數
    RingCallback on_ring_;
    Display* display_ = nullptr;
    lv_obj_t* ring_screen_ = nullptr;  // 響鈴畫面（全螢幕，搖擺的鬧鐘）

    void Save();  // 需持有 mutex_
    static void Task(void* arg);
    void Ring(const std::string& label);
    void ShowRingScreen(const std::string& label);
    void HideRingScreen();
    void UpdateStatusBar();
};
