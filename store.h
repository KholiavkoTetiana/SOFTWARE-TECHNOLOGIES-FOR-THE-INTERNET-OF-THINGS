#pragma once
#include <Arduino.h>

// Енергонезалежна пам'ять налаштувань — NVS (бібліотека Preferences), простір імен "ptir".
// Це «ретентивні змінні» нашого ПЛК: те, що має пережити перезапуск і зникнення живлення.
// Флеш-пам'ять витримує обмежену кількість стирань, тому пишемо лише змінені значення,
// а часто змінюваний стан світлодіода — із затримкою (LED_SAVE_MS після останньої зміни).

struct StoreStats {
  uint32_t writes;       // скільки разів справді записано в NVS з моменту запуску
  uint32_t skipped;      // скільки записів пропущено: значення не змінилось
  uint16_t used, free, total;   // записи NVS (по 32 байти) — з nvs_get_stats()
  uint8_t  namespaces;
};

void     storeBegin(bool crashed);                       // відкрити простір, лічильник запусків +1;
                                                         // crashed — попередній запуск закінчився аварією
uint32_t storeBoots();                                   // номер цього запуску (1, 2, 3, …)
bool     storeSafeMode();                                // SAFE_CRASHES аварій поспіль: не відновлювати з NVS
uint8_t  storeCrashes();                                 // скільки аварійних перезапусків поспіль

bool     storeLoadLed(uint8_t& mode, uint8_t& bright);   // false — нічого не збережено або дані зіпсовані
void     storeSaveLed(uint8_t mode, uint8_t bright);     // відкладений запис (через LED_SAVE_MS)

bool     storeLoadBroker(char* host, size_t len, uint16_t& port);
void     storeSaveBroker(const char* host, uint16_t port);
void     storeClearBroker();                             // повернутися до брокера з variant.h

bool     storeLoadConfig(char* json, size_t len);        // конфігурація — тим самим JSON, що й config/state
void     storeSaveConfig(const char* json);

void     storeUpdate(uint32_t now);                      // відкладені записи: з кожного проходу loop()
void     storeFlush();                                   // записати відкладене негайно (перед перезапуском)
void     storeErase();                                   // фабричне скидання: стерти простір "ptir"
void     storeStats(StoreStats& s);

// Для віджетів сторінки (робота №5, табл. 5.19): довільні значення в тому самому просторі.
uint32_t storeGetU32(const char* key, uint32_t def);
void     storePutU32(const char* key, uint32_t v);                 // пише, лише якщо значення інше
size_t   storeGetBlob(const char* key, void* buf, size_t len);     // 0 — немає або інший розмір
void     storePutBlob(const char* key, const void* buf, size_t len);
