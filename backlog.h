#pragma once
#include <Arduino.h>

// Офлайн-буфер телеметрії (store-and-forward, «зберегти і переслати»).
// Поки зв'язку з брокером немає, записи телеметрії накопичуються; після підключення прошивка
// пересилає їх у <префікс>/backlog — із часом вимірювання, а не часом надсилання.
// Політика заповненого буфера — BACKLOG_POLICY у variant.h (табл. 5.11 методички):
//   1 — RAM, нове витісняє найстаріше;       2 — RAM, проріджування (кожен другий запис);
//   3 — LittleFS, нове витісняє найстаріше;  4 — LittleFS, нові записи не приймаються.
// Працює лише з loop().

struct BacklogRec {
  uint32_t seq;        // номер телеметрії (seq)
  uint32_t ts;         // час вимірювання, с від 1970 (UTC); 0 — годинник ще не синхронізовано
  uint32_t up;         // с від запуску прошивки
  uint16_t boot;       // номер запуску: разом з up впорядковує записи і без годинника
  uint8_t  led;        // режим світлодіода (0 OFF … 3 BREATH)
  uint8_t  bright;
  uint8_t  fsm;        // номер стану автомата (0 …)
  uint8_t  flags;      // біт 0 — є значення датчика, біт 1 — є значення з інтернету
  uint8_t  reserved[2];
  float    sensor;
  float    api;
};
static_assert(sizeof(BacklogRec) == 28, "запис буфера — 28 байтів");

struct BacklogStats {
  uint32_t pushed;     // скільки записів прийнято в буфер
  uint32_t sent;       // скільки переслано після відновлення зв'язку
  uint32_t dropped;    // скільки втрачено (витіснено, проріджено або не прийнято)
  uint16_t count, capacity;
  uint16_t stride;     // політика 2: у буфер іде кожен stride-й запис
};

void        backlogBegin();
bool        backlogPush(const BacklogRec& r);   // false — запис не збережено (політика заповненого буфера)
bool        backlogPeek(BacklogRec& r);         // найстаріший запис
void        backlogPop();                       // переслано — прибрати
void        backlogClear();
uint16_t    backlogCount();
void        backlogStats(BacklogStats& s);
const char* backlogPolicyName();                // "ram-drop-oldest" | "ram-decimate" | "fs-drop-oldest" | "fs-drop-new"
