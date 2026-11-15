#include "health.h"
#include "variant.h"
#include <esp_task_wdt.h>   // знадобиться в завданні 7
#include <esp_system.h>

static const uint32_t HEAP_WARN_BYTES = 30000;   // нижче — попередження в журналі
static const uint32_t HEAP_OK_BYTES   = 40000;   // вище — попередження знято (гістерезис)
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
  Serial.printf("BOOT: reason=%s\n", healthResetReason());
  // TODO (Л3, завдання 7): сторожовий таймер задач (п. 3.1.11 методички).
  //   Ядро вже створило TWDT (5 с, з перезапуском), але за жодною задачею він не стежить.
  //   1) esp_task_wdt_reconfigure() з тайм-аутом WDT_TIMEOUT_S, trigger_panic = true
  //      і idle_core_mask = 1 (стежити й за задачею простою);
  //   2) esp_task_wdt_add(nullptr) — підписати задачу loopTask (у ній виконуються setup() і loop());
  //   3) журнал "WDT: ON timeout=<с>s".
  //   Не забудьте підписати й задачу mqtt (mqtt.cpp) і скидати таймер у healthFeed().
  Serial.println("WDT: OFF");
}

// TODO (Л3, завдання 7): «я живий» — скинути сторожовий таймер поточної задачі.
// Поки задача не підписана, викликати esp_task_wdt_reset() не можна: ядро засипле журнал помилками.
void healthFeed() {}

void healthHeap(HeapInfo& h) {
  h.freeBytes = ESP.getFreeHeap();
  h.minFree = ESP.getMinFreeHeap();
  h.maxBlock = ESP.getMaxAllocHeap();
}

void healthCheckHeap() {
  uint32_t f = ESP.getFreeHeap();
  if (!heapLow && f < HEAP_WARN_BYTES) {
    heapLow = true;
    Serial.printf("HEAP: LOW free=%lu min=%lu\n", (unsigned long)f, (unsigned long)ESP.getMinFreeHeap());
  } else if (heapLow && f > HEAP_OK_BYTES) {
    heapLow = false;
    Serial.printf("HEAP: OK free=%lu\n", (unsigned long)f);
  }
}

void healthHang() {
  Serial.println("HANG: loop stopped");
  // Імітація «завислої» програми: цикл чекає на те, що ніколи не станеться.
  // delay() віддає процесор, тож інші задачі (кнопка, MQTT) працюють далі —
  // але loop() більше не скидає сторожовий таймер.
  for (;;) delay(1000);
}
