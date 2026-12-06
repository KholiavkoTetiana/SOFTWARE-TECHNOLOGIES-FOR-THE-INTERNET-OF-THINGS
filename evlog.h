#pragma once
#include <Arduino.h>

// Журнал подій у LittleFS. Формат зберігання — EVLOG_FORMAT у variant.h (табл. 5.5 методички):
//   1 — CSV: рядок на подію, роздільник «;», локальний час; два файли по LOG_FILE_MAX (ротація);
//   2 — JSON Lines: об'єкт JSON на рядок, час в UTC (ISO 8601); два файли по LOG_FILE_MAX;
//   3 — двійкове кільце сегментів: записи по 64 байти у 8 файлах по 64 записи, найстаріший перезаписується.
// Події додає лише loop(); у флеш-пам'ять вони йдуть пакетами — evlogUpdate() з loop() (п. 5.1.4 методички).
// Читати можна з будь-якої задачі (веб-сервер) — доступ до файлів під м'ютексом.

struct LogRec {
  uint32_t n;          // наскрізний номер події: після перезапуску продовжується
  uint32_t t;          // час події, с від 1970 (UTC); 0 — годинник ще не синхронізовано
  uint32_t up;         // с від запуску прошивки
  uint16_t boot;       // номер запуску (лічильник у NVS)
  char     src[6];     // джерело: BOOT, NET, MQTT, FSM, CFG, LED, WEB, BUF, SYS
  char     msg[44];    // текст події (довший обрізається)
};
static_assert(sizeof(LogRec) == 64, "запис двійкового журналу — 64 байти");

struct LogStats {
  uint32_t added;      // подій з моменту запуску
  uint32_t batches;    // скільки разів журнал записувався у флеш-пам'ять (пакетів)
  uint32_t rotations;  // ротацій файлів (формати 1, 2) або перезаписаних записів кільця (формат 3)
  uint32_t lastN;      // номер останньої події
  uint32_t bytes;      // розмір журналу на флеш-пам'яті
  uint16_t records;    // скільки подій зараз зберігається
};

bool        evlogBegin(uint16_t boot, uint32_t bootMs);   // змонтувати LittleFS (порожню — відформатувати),
                                                          // знайти останній номер; bootMs — millis() старту
bool        evlogFsOk();
void        evlogFsInfo(uint32_t& total, uint32_t& used);
void        evlogAdd(const char* src, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
// Останні події (не більше max) з номером більшим за afterN — від старіших до новіших; разом із ще не
// записаними (пакет у RAM).
uint16_t    evlogTail(uint16_t max, uint32_t afterN, void (*cb)(const LogRec& r, void* ctx), void* ctx);
void        evlogClear();
void        evlogUpdate(uint32_t now);    // з loop(): записати пакет, якщо настав час
void        evlogFlush();                 // записати пакет негайно (перед перезапуском)
void        evlogStats(LogStats& s, bool withBytes = true);   // withBytes — порахувати розмір файлів
const char* evlogFormatName();            // "csv" | "jsonl" | "ring"
void        evlogTime(const LogRec& r, char* buf, size_t len);   // час події текстом (локальний) або ""
void        evlogOnAdd(void (*fn)(const LogRec& r));   // хто дізнається про нову подію (веб-сторінка)
void        evlogLock();                  // для інших модулів, що працюють з файлами LittleFS
void        evlogUnlock();
