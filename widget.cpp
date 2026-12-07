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
struct BootRec {
  uint32_t boot;         // номер запуску (0 — порожній запис)
  uint32_t t;            // час запуску, с від 1970 (UTC); 0 — ще невідомий (годинник не синхронізовано)
  char     reason[12];   // причина скидання: POWERON, SW, PANIC, TASK_WDT, …
};
static_assert(sizeof(BootRec) == 20, "запис історії запусків — 20 байтів");
static const uint8_t BOOT_LOG_N = 10;
static BootRec bootLog[BOOT_LOG_N];          // [0] — поточний запуск; під м'ютексом mtx
static bool timeSaved = false;               // час поточного запуску вже дописано

static uint8_t bootLogCount() {
  uint8_t n = 0;
  while (n < BOOT_LOG_N && bootLog[n].boot) n++;
  return n;
}

void widgetBegin() {
  memset(bootLog, 0, sizeof(bootLog));
  // Блоб іншого розміру (стара прошивка) storeGetBlob() не читає — історія почнеться заново.
  if (!storeGetBlob("boot_log", bootLog, sizeof(bootLog))) memset(bootLog, 0, sizeof(bootLog));
  for (uint8_t i = 0; i < BOOT_LOG_N; i++) {          // перевіряємо прочитане, як і будь-які дані з флеш-пам'яті
    bootLog[i].reason[sizeof(bootLog[i].reason) - 1] = '\0';
    if (!bootLog[i].boot) { memset(&bootLog[i], 0, (BOOT_LOG_N - i) * sizeof(BootRec)); break; }
  }
  memmove(&bootLog[1], &bootLog[0], (BOOT_LOG_N - 1) * sizeof(BootRec));   // найстаріший випадає
  bootLog[0].boot = storeBoots();
  bootLog[0].t = 0;                                    // годинник ще не йде: час допишемо пізніше
  strlcpy(bootLog[0].reason, healthResetReason(), sizeof(bootLog[0].reason));
  timeSaved = false;
  storePutBlob("boot_log", bootLog, sizeof(bootLog));
  Serial.printf("NVS: SAVED boot_log n=%u\n", bootLogCount());
}

void widgetUpdate(uint32_t, const WidgetIn& in) {
  if (timeSaved || !in.timeOk) return;
  // Час запуску = час NTP − час роботи: запуск був in.upS секунд тому.
  uint32_t t = (uint32_t)time(nullptr) - in.upS;
  {
    std::lock_guard<std::mutex> g(mtx);
    bootLog[0].t = t;
  }
  timeSaved = true;
  storePutBlob("boot_log", bootLog, sizeof(bootLog));  // пише лише loop(), тож читати без м'ютексу тут можна
  Serial.println("NVS: SAVED boot_log time");
}

void widgetRoutes(AsyncWebServer& server) {
  server.on("/api/boots", HTTP_GET, [](AsyncWebServerRequest* r) {
    BootRec copy[BOOT_LOG_N];
    {
      std::lock_guard<std::mutex> g(mtx);   // обробник — у задачі async_tcp: копія під м'ютексом
      memcpy(copy, bootLog, sizeof(copy));
    }
    JsonDocument d;
    JsonArray a = d.to<JsonArray>();
    for (uint8_t i = 0; i < BOOT_LOG_N && copy[i].boot; i++) {
      JsonObject o = a.add<JsonObject>();
      o["boot"] = copy[i].boot;
      char ts[20] = "";
      if (copy[i].t) {
        time_t t = copy[i].t;
        struct tm lt;
        localtime_r(&t, &lt);                  // місцевий час (пояс Europe/Kyiv задано на старті)
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &lt);
      }
      o["time"] = ts;
      o["reason"] = copy[i].reason;
    }
    char buf[900];                             // 10 × ≈ 60 байтів
    serializeJson(d, buf, sizeof(buf));
    sendJson(r, buf);
  });
}
bool widgetCommand(const char*, const char*, char*, size_t, bool& handled) { handled = false; return false; }
// ver змінюється, коли змінилась історія (новий запуск або дописаний час): сторінка тоді перечитає /api/boots.
void widgetState(JsonObject o) { o["ver"] = storeBoots() * 2 + (timeSaved ? 1 : 0); }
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
