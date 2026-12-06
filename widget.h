#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

class AsyncWebServer;

// Віджет сторінки і його ендпоїнти — WEB_WIDGET у variant.h (табл. 5.19 методички):
//   1 — графік датчика (історія в RAM),        2 — лічильники ресурсу (NVS, періодичний запис),
//   3 — історія запусків (NVS, блоб),           4 — файли LittleFS (список, завантаження, вивантаження),
//   5 — резервна копія і фабричне скидання,     6 — Wi-Fi і сканер мереж (результати — CSV у LittleFS).

// Що віджету треба знати від loop() (дані, якими володіє основний цикл).
struct WidgetIn {
  bool     ledOn;          // світлодіод світить (режим не OFF)
  uint8_t  fsmState;       // номер стану автомата — для лічильника переходів
  bool     sensorOk;
  float    sensor;
  bool     timeOk;         // годинник синхронізовано (NTP)
  uint32_t upS;            // час роботи прошивки, с
};

void        widgetBegin();                              // з setup(): після store, evlog і web
void        widgetUpdate(uint32_t now, const WidgetIn& in);   // з loop()
void        widgetRoutes(AsyncWebServer& server);       // ендпоїнти віджета (викликає webBegin())
bool        widgetCommand(const char* topic, const char* payload, char* err, size_t len,
                          bool& handled);               // команди віджета з черги (у loop())
void        widgetState(JsonObject o);                  // поля віджета в знімку стану
void        widgetFlush();                              // перед перезапуском: записати незбережене
const char* widgetName();                               // "chart" | "counters" | "boots" | "files" | "backup" | "wifi"
