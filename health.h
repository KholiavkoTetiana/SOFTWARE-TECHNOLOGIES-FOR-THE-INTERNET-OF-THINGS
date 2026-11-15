#pragma once
#include <Arduino.h>

// «Здоров'я» прошивки: причина останнього скидання, сторожовий таймер задач (TWDT),
// контроль купи.
struct HeapInfo {
  uint32_t freeBytes;   // вільно зараз
  uint32_t minFree;     // найменше вільне значення з моменту запуску
  uint32_t maxBlock;    // найбільший суцільний блок (фрагментація)
};

void        healthBegin();                 // журнал BOOT і WDT, підписує задачу loop() на TWDT
void        healthFeed();                  // «я живий» від loop(): викликати в кожному проході
const char* healthResetReason();           // POWERON, SW, PANIC, TASK_WDT, INT_WDT, BROWNOUT, …
void        healthHeap(HeapInfo& h);
void        healthCheckHeap();             // журнал HEAP: LOW при перетині порогу
void        healthHang();                  // навмисне зависання loop() — перевірка TWDT
