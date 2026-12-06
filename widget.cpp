#include "widget.h"
#include "variant.h"
#include "web.h"
#include "store.h"
#include "evlog.h"
#include "health.h"
#include "sensor.h"
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <mutex>

// Дані віджета ділять loop() (пише) і обробники запитів у задачі async_tcp (читають) — під м'ютексом.
[[maybe_unused]] static std::mutex mtx;

// Відповідь JSON з обробника запиту (задача async_tcp).
[[maybe_unused]] static void sendJson(AsyncWebServerRequest* r, const char* json) {
  AsyncWebServerResponse* resp = r->beginResponse(200, "application/json", json);
  resp->addHeader("Cache-Control", "no-store");
  r->send(resp);
}

// TODO (Л5, завдання 7): віджет свого варіанта (WEB_WIDGET, табл. 5.19 методички) — сервер тут,
//   сторінка — у web_page.h. Заглушки нижче лише компілюються: GET-ендпоїнт відповідає {"todo":true}.

// ======================= 1. Графік датчика =======================
#if WEB_WIDGET == 1
// Історія в RAM: 120 точок раз на 5 с (10 хв). widgetUpdate() — нова точка [час роботи, с; значення],
// у кільце (під м'ютексом) і відразу на сторінки: webPush("point", "[up,value]").
// GET /api/history → {"period":5,"name":"temp","unit":"C","points":[[up,v], …]} — від старіших до новіших.
void widgetBegin() {}
void widgetUpdate(uint32_t, const WidgetIn&) {}
void widgetRoutes(AsyncWebServer& server) {
  server.on("/api/history", HTTP_GET, [](AsyncWebServerRequest* r) { sendJson(r, "{\"todo\":true}"); });
}
bool widgetCommand(const char*, const char*, char*, size_t, bool& handled) { handled = false; return false; }
void widgetState(JsonObject) {}
void widgetFlush() {}
const char* widgetName() { return "chart"; }

// ======================= 2. Лічильники ресурсу =======================
#elif WEB_WIDGET == 2
// «Мотогодини»: сумарний час світіння (on_s), кількість вмикань (starts), переходів автомата (fsm).
// Відновити з NVS у widgetBegin() (storeGetU32: "cnt_on", "cnt_starts", "cnt_fsm"; рядок
// "NVS: RESTORE counters on=<с>s starts=<n> fsm=<n>"), рахувати у widgetUpdate() (WidgetIn: ledOn, fsmState),
// записувати раз на 60 с, якщо змінились, і в widgetFlush() (перед перезапуском);
// рядок "NVS: SAVED counters on=…s starts=… fsm=… (<причина>)".
// GET /api/counters → {"on_s":…,"starts":…,"fsm":…,"save_s":60,"saved_ago":…};
// POST /api/counters/reset {"confirm":"yes"} → команда counters/reset (webCommandRoute), виконує widgetCommand().
// У знімку стану (widgetState): "counters":{"on_s","starts","fsm","saved_ago"}.
void widgetBegin() {}
void widgetUpdate(uint32_t, const WidgetIn&) {}
void widgetRoutes(AsyncWebServer& server) {
  server.on("/api/counters", HTTP_GET, [](AsyncWebServerRequest* r) { sendJson(r, "{\"todo\":true}"); });
}
bool widgetCommand(const char*, const char*, char*, size_t, bool& handled) { handled = false; return false; }
void widgetState(JsonObject) {}
void widgetFlush() {}
const char* widgetName() { return "counters"; }

// ======================= 3. Історія запусків =======================
#elif WEB_WIDGET == 3
// Останні 10 запусків — блоб NVS "boot_log" (масив структур {boot, t, reason}, найновіший першим).
// widgetBegin(): прочитати (storeGetBlob), зсунути, додати поточний запуск (storeBoots(), healthResetReason(), t = 0),
// записати (storePutBlob); рядок "NVS: SAVED boot_log n=<записів>".
// widgetUpdate(): коли вперше in.timeOk — час запуску = time(nullptr) − in.upS, записати ще раз
// ("NVS: SAVED boot_log time").
// GET /api/boots → [{"boot":5,"time":"2026-09-22 10:00:00","reason":"SW"}, …] — місцевий час або "".
void widgetBegin() {}
void widgetUpdate(uint32_t, const WidgetIn&) {}
void widgetRoutes(AsyncWebServer& server) {
  server.on("/api/boots", HTTP_GET, [](AsyncWebServerRequest* r) { sendJson(r, "[]"); });
}
bool widgetCommand(const char*, const char*, char*, size_t, bool& handled) { handled = false; return false; }
void widgetState(JsonObject) {}
void widgetFlush() {}
const char* widgetName() { return "boots"; }

// ======================= 4. Файли LittleFS =======================
#elif WEB_WIDGET == 4
// GET /api/files → {"fs":{"total","used"},"nvs":{"used","free","total"},"files":[{"name","size","locked"}, …]};
// GET /api/file?name=/log.csv → вміст файлу (r->send(LittleFS, name, тип, true));
// POST /api/file — multipart/form-data, поле file, до 16 КБ, ім'я 1…24 символи A-Z a-z 0-9 . _ -;
//   файли /log.* і /backlog.* зайняті (locked) — їх не можна ні замінити, ні видалити;
// DELETE /api/file?name=… → команда file/delete для loop() (webQueueCommand), виконує widgetCommand().
// Файлові операції — під evlogLock() / evlogUnlock(): флеш-пам'ять ділять журнал і буфер.
void widgetBegin() {}
void widgetUpdate(uint32_t, const WidgetIn&) {}
void widgetRoutes(AsyncWebServer& server) {
  server.on("/api/files", HTTP_GET, [](AsyncWebServerRequest* r) { sendJson(r, "{\"todo\":true}"); });
}
bool widgetCommand(const char*, const char*, char*, size_t, bool& handled) { handled = false; return false; }
void widgetState(JsonObject) {}
void widgetFlush() {}
const char* widgetName() { return "files"; }

// ======================= 5. Резервна копія і фабричне скидання =======================
#elif WEB_WIDGET == 5
// Логіка — у ptir.ino (backupJson(), backupRestore(), factoryRequest()); тут лише маршрути:
//   GET  /api/backup → команда backup/get (webQueueCommand) — відповідь з даними дає loop() (webReplyJson);
//   POST /api/restore → backup/restore, тіло як є;   POST /api/factory {"confirm":"FACTORY"} → factory, поле confirm.
void widgetBegin() {}
void widgetUpdate(uint32_t, const WidgetIn&) {}
void widgetRoutes(AsyncWebServer& server) {
  server.on("/api/backup", HTTP_GET, [](AsyncWebServerRequest* r) { sendJson(r, "{\"todo\":true}"); });
}
bool widgetCommand(const char*, const char*, char*, size_t, bool& handled) { handled = false; return false; }
void widgetState(JsonObject) {}
void widgetFlush() {}
const char* widgetName() { return "backup"; }

// ======================= 6. Wi-Fi і сканер мереж =======================
#elif WEB_WIDGET == 6
// GET /api/wifi → поточне підключення: ssid, bssid, channel, rssi, ip, gateway, mask, dns, mac, hostname;
// POST /api/wifi/scan {"cmd":"start"} → команда wifi/scan: асинхронне сканування WiFi.scanNetworks(true, true),
//   рядок "WIFI: SCAN START"; у widgetUpdate() — WiFi.scanComplete(): поки WIFI_SCAN_RUNNING — чекати,
//   потім переписати до 20 мереж у RAM (під м'ютексом), дописати рядки CSV у /scan.csv
//   ("time;ssid;bssid;channel;rssi;auth"), WiFi.scanDelete(), рядок "WIFI: SCAN n=<мереж> t=<мс>ms",
//   живе оновлення webPush("scan", …);
// GET /api/wifi/scan → {"at":"…","t_ms":…,"networks":[{"ssid","bssid","ch","rssi","auth"}, …]};
// у знімку стану (widgetState): "scanning": true | false.
void widgetBegin() {}
void widgetUpdate(uint32_t, const WidgetIn&) {}
void widgetRoutes(AsyncWebServer& server) {
  server.on("/api/wifi", HTTP_GET, [](AsyncWebServerRequest* r) { sendJson(r, "{\"todo\":true}"); });
}
bool widgetCommand(const char*, const char*, char*, size_t, bool& handled) { handled = false; return false; }
void widgetState(JsonObject) {}
void widgetFlush() {}
const char* widgetName() { return "wifi"; }
#else
  #error "WEB_WIDGET має бути 1..6"
#endif
