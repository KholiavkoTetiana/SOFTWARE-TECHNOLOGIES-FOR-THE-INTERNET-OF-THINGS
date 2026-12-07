#include "health.h"
#include "variant.h"
#include "evlog.h"
#include <esp_task_wdt.h>   // знадобиться в завданні 7
#include <esp_system.h>

// Робота №5: пороги перераховано під новий бюджет пам'яті. На S2 без PSRAM (Wokwi) з веб-сервером вільно
// ≈ 75 КБ, і кожен HTTPS-запит штатно опускає купу до ≈ 23 КБ (TLS — два буфери по 16 КБ). Попередження
// має означати небезпеку, а не звичайну роботу: нижче 16 КБ рукостискання TLS уже може не вдатися.
static const uint32_t HEAP_WARN_BYTES = 16000;   // нижче — попередження в журналі
static const uint32_t HEAP_OK_BYTES   = 24000;   // вище — попередження знято (гістерезис)
static bool heapLow = false;

const char* healthResetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "POWERON";    // увімкнули живлення (у Wokwi — старт симуляції)
    case ESP_RST_SW:        return "SW";         // ESP.restart()
    case ESP_RST_PANIC:     return "PANIC";      // виняток, abort()
    case ESP_RST_INT_WDT:   return "INT_WDT";    // переривання заблоковані надто довго
    case ESP_RST_TASK_WDT:  return "TASK_WDT";   // задача не скинула сторожовий таймер
    case ESP_RST_WDT:       return "WDT";        // інші сторожові таймери
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";   // просіла напруга живлення
    case ESP_RST_EXT:       return "EXT";        // кнопка RST
    default:                return "OTHER";
  }
}

void healthBegin() {
  Serial.printf("[L3] BOOT: reason=%s\r\n", healthResetReason());
  // TODO (Л3, завдання 7): сторожовий таймер задач (п. 3.1.11 методички).
  //   Ядро вже створило TWDT (5 с, з перезапуском), але за жодною задачею він не стежить.
  //   1) esp_task_wdt_reconfigure() з тайм-аутом WDT_TIMEOUT_S, trigger_panic = true
  //      і idle_core_mask = 1 (стежити й за задачею простою);
  //   2) esp_task_wdt_add(nullptr) — підписати задачу loopTask (у ній виконуються setup() і loop());
  //   3) журнал "[L3] WDT: ON timeout=<с>s".
  //   Не забудьте підписати й задачу mqtt (mqtt.cpp) і скидати таймер у healthFeed().
  esp_task_wdt_config_t config = {
    .timeout_ms = WDT_TIMEOUT_S * 1000,
    .idle_core_mask = 1,
    .trigger_panic = true
  };
  esp_task_wdt_reconfigure(&config);
  esp_task_wdt_add(nullptr);
  Serial.printf("[L3] WDT: ON timeout=%ds\r\n", WDT_TIMEOUT_S);
}

// TODO (Л3, завдання 7): «я живий» — скинути сторожовий таймер поточної задачі.
// Поки задача не підписана, викликати esp_task_wdt_reset() не можна: ядро засипле журнал помилками.
// Скидання виконується тільки для задач, які підписані на TWDT.
void healthFeed() { esp_task_wdt_reset(); }

void healthHeap(HeapInfo& h) {
  h.freeBytes = ESP.getFreeHeap();
  h.minFree = ESP.getMinFreeHeap();
  h.maxBlock = ESP.getMaxAllocHeap();
}

void healthCheckHeap() {
  uint32_t f = ESP.getFreeHeap();
  if (!heapLow && f < HEAP_WARN_BYTES) {
    heapLow = true;
    Serial.printf("[L3] HEAP: LOW free=%lu min=%lu\r\n", (unsigned long)f, (unsigned long)ESP.getMinFreeHeap());
    evlogAdd("SYS", "heap low free=%lu", (unsigned long)f);   // робота №5
  } else if (heapLow && f > HEAP_OK_BYTES) {
    heapLow = false;
    Serial.printf("[L3] HEAP: OK free=%lu\r\n", (unsigned long)f);
  }
}

void healthHang() {
  Serial.println("[L3] HANG: loop stopped");
  // Імітація «завислої» програми: цикл чекає на те, що ніколи не станеться.
  // delay() віддає процесор, тож інші задачі (кнопка, MQTT) працюють далі —
  // але loop() більше не скидає сторожовий таймер.
  for (;;) delay(1000);
}
