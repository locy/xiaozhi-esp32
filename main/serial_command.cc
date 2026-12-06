#include "serial_command.h"

#include <driver/usb_serial_jtag.h>
#include <driver/usb_serial_jtag_vfs.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <string>

#include "application.h"
#include "board.h"
#include "display.h"
#include "mcp_server.h"

static const char* TAG = "SerialCmd";
static constexpr size_t kMaxLine = 512;

static void HandleLine(const std::string& line) {
    auto& app = Application::GetInstance();
    if (line.rfind("@@ota ", 0) == 0) {
        std::string url = line.substr(6);
        ESP_LOGI(TAG, "serial OTA from %s", url.c_str());
        // 成功會重開不返回；失敗時 UpgradeFirmware 會恢復音訊並繼續執行舊版
        if (!app.UpgradeFirmware(url, "serial")) {
            ESP_LOGE(TAG, "serial OTA failed");
        }
    } else if (line.rfind("@@mcp ", 0) == 0) {
        // 測試用：直接呼叫裝置端 MCP（JSON-RPC），回應只寫 log，不送 server
        McpServer::GetInstance().ParseMessage(line.substr(6), [](const std::string& resp) {
            ESP_LOGI(TAG, "mcp: %s", resp.c_str());
        });
    } else if (line == "@@flashing") {
        ESP_LOGI(TAG, "wired flashing announced");
        app.Schedule([]() {
            auto display = Board::GetInstance().GetDisplay();
            display->SetStatus("燒錄中");
            display->SetEmotion("download");  // yunliao-s3 顯示施工圖示
            display->SetChatMessage("system", "接線燒錄中，請勿拔線");
        });
    }
}

static void SerialCommandTask(void*) {
    std::string line;
    uint8_t buf[64];
    for (;;) {
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), portMAX_DELAY);
        for (int i = 0; i < n; i++) {
            char c = static_cast<char>(buf[i]);
            if (c == '\r' || c == '\n') {
                if (line.rfind("@@", 0) == 0) {
                    HandleLine(line);
                }
                line.clear();
            } else if (line.size() < kMaxLine) {
                line += c;
            }
        }
    }
}

void StartSerialCommand() {
    usb_serial_jtag_driver_config_t config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t err = usb_serial_jtag_driver_install(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_serial_jtag_driver_install failed: %s", esp_err_to_name(err));
        return;
    }
    // 讓次要主控台（USB）的 log 也走驅動，避免與驅動搶 FIFO
    usb_serial_jtag_vfs_use_driver();
    // OTA 下載（HTTP＋寫 flash）在本 task 執行，堆疊給足
    if (xTaskCreate(SerialCommandTask, "serial_cmd", 8192, nullptr, 3, nullptr) != pdPASS) {
        ESP_LOGE(TAG, "create serial_cmd task failed");
    }
}
