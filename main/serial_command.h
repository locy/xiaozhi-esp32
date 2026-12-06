// USB 序列埠指令（yunliao-zh-tw 分支）：讓電腦端經 eink-devtools relay 觸發 Wi-Fi 更新、顯示燒錄提示。
//   @@ota <url>   從 url 下載 app 並寫入另一個 OTA 分區（官方 UpgradeFirmware：停語音、螢幕顯示進度、完成重開）
//   @@flashing    螢幕顯示「接線燒錄中」（esptool 接著會把晶片重開進下載模式）
#pragma once

void StartSerialCommand();
