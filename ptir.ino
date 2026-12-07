// ПТІР · Лабораторна робота №5 — локальний інтерфейс і збереження стану (шаблон).
// Основа — роботи №1–4: світлодіод із ШІМ, кнопка з жестами, Wi-Fi, час, дані з інтернету, датчик,
// дисплей, MQTT (телеметрія, команди, конфігурація, LWT), автомат станів, сторожовий таймер, MQTT Discovery.
// Додано: NVS (store.cpp), журнал подій у LittleFS (evlog.cpp), веб-сервер (web.cpp, web_page.h),
// офлайн-буфер (backlog.cpp), віджет сторінки (widget.cpp); у цьому файлі — розділ «Робота №5».
// Позначки TODO (Л5, …) — завдання цієї роботи; позначки попередніх робіт — у вашому проєкті вже зроблено.
#include "board.h"
#include "variant.h"
#include "led.h"
#include "button.h"
#include "net.h"
#include "sensor.h"
#include "screen.h"
#include "mqtt.h"
#include "fsm.h"
#include "health.h"
#include "ha.h"
#include "store.h"
#include "evlog.h"
#include "backlog.h"
#include "web.h"
#include "widget.h"
#include <ArduinoJson.h>
#include <LittleFS.h>

enum class Mode : uint8_t { OFF, ON, BLINK, BREATH };
static const char* MODE_NAMES[] = { "OFF", "ON", "BLINK", "BREATH" };

static Mode mode = Mode::OFF;
static float brightness = 100;   // %
// TODO (Л1, завдання 4): додайте змінні, потрібні вашій схемі жестів (улюблена яскравість, блокування тощо).

// Робота №4: час від запуску прошивки. millis() — системний таймер, і в симуляторі (перевірено на C3)
// він після ESP.restart() не скидається: «час роботи» рахуємо від моменту старту setup().
static uint32_t bootMs = 0;
static uint32_t uptimeMs() { return millis() - bootMs; }

// ---------- Патерн режиму BLINK: тривалості [увімк, вимк, увімк, вимк, …], мс ----------
// TODO (Л1, завдання 2): замініть приклад на патерн BLINK_PATTERN з вашого варіанта (таблиця патернів у методичці).
static const uint16_t PATTERN_STEPS[] = { 200, 200, 200, 1000 };

static void selectPattern(const uint16_t*& steps, uint8_t& count) {
  steps = PATTERN_STEPS;
  count = sizeof(PATTERN_STEPS) / sizeof(PATTERN_STEPS[0]);
}

// ---------- Режими ----------
static void refreshLed() {
  switch (mode) {
    case Mode::OFF:    ledStatic(0); break;
    case Mode::ON:     ledStatic(brightness); break;
    case Mode::BLINK: {
      const uint16_t* steps; uint8_t count;
      selectPattern(steps, count);
      ledStartPattern(steps, count, brightness);
      break;
    }
    case Mode::BREATH: ledStartBreath(brightness, 3000); break;
  }
}

static void setMode(Mode m) {
  mode = m;
  refreshLed();
  Serial.printf("[L1] MODE: %s\r\n", MODE_NAMES[(int)mode]);
  storeSaveLed((uint8_t)mode, (uint8_t)lroundf(brightness));   // робота №5: у NVS — із затримкою (store.cpp)
}

static void setBrightness(float b, bool report = true) {
  brightness = constrain(b, 0.0f, 100.0f);
  refreshLed();
  if (report) Serial.printf("[L1] BRIGHT: %.0f\r\n", brightness);
  storeSaveLed((uint8_t)mode, (uint8_t)lroundf(brightness));
}

// ---------- Жести → дії (Варіант 20: Схема 2) ----------
static void publishGesture(Gesture g);   // робота №4, нижче

static void onGesture(Gesture g) {
  if (g != Gesture::HOLD && g != Gesture::LONG_END) {
    Serial.printf("[L1] GESTURE: %s\r\n", gestureName(g));
    publishGesture(g);                     // робота №4: жест — подія для HA
  }

  // Л4, завдання 4: блокування кнопки (KIT_LOCK) — не в наборі варіанта 20 (HA_KIT 1: екран + сторінка).

  switch (g) {
    case Gesture::CLICK:
      // Цикл режимів: OFF → ON → BLINK → BREATH → OFF
      switch (mode) {
        case Mode::OFF:    setMode(Mode::ON);     break;
        case Mode::ON:     setMode(Mode::BLINK);  break;
        case Mode::BLINK:  setMode(Mode::BREATH); break;
        case Mode::BREATH: setMode(Mode::OFF);    break;
      }
      break;

    case Gesture::DOUBLE:
      // Збільшення яскравості на 25% по колу: 25 → 50 → 75 → 100 → 25
      if (brightness >= 100) {
        setBrightness(25);
      } else {
        setBrightness(brightness + 25);
      }
      break;

    case Gesture::LONG:
      // Вимкнення з будь-якого стану
      setMode(Mode::OFF);
      break;

    case Gesture::HOLD:
    case Gesture::LONG_END:
      break;
  }
}

// ====================== Робота №3: MQTT, автомат станів, конфігурація ======================

// ---------- Світлодіод як сутність MQTT ----------
// Формат — «JSON-світильник» Home Assistant (знадобиться в роботі №4):
//   {"state":"ON","brightness":40,"effect":"blink"}, яскравість 0..100, ефекти solid | blink | breath.
static const char* const EFFECTS[] = { "solid", "solid", "blink", "breath" };   // індекс = Mode

static void ledToJson(char* buf, size_t len) {
  JsonDocument d;
  d["state"] = mode == Mode::OFF ? "OFF" : "ON";
  d["brightness"] = (int)lroundf(brightness);
  d["effect"] = EFFECTS[(int)mode];
  serializeJson(d, buf, len);
}

// Публікує стан світлодіода, якщо він змінився, але не частіше LED_PUBLISH_MS:
// плавне регулювання (схема 6) змінює яскравість 20 разів на секунду — брокеру це ні до чого.
static void publishLed(uint32_t now, bool force) {
  static const uint32_t LED_PUBLISH_MS = 300;
  static int lastMode = -1, lastBright = -1;
  static uint32_t lastAt = 0;
  int b = (int)lroundf(brightness);
  if (!mqttOnline()) return;
  if (!force && ((int)mode == lastMode && b == lastBright)) return;
  if (!force && now - lastAt < LED_PUBLISH_MS) return;
  char buf[96];
  ledToJson(buf, sizeof(buf));
  if (mqttPublish("led/state", buf, true)) {
    lastMode = (int)mode;
    lastBright = b;
    lastAt = now;
  }
}

// led/set: "ON" | "OFF" | "TOGGLE" або JSON з будь-якими з полів state, brightness, effect.
static bool ledCommand(const char* payload, char* err, size_t errLen) {
  if (!strcasecmp(payload, "ON"))     { if (mode == Mode::OFF) setMode(Mode::ON); return true; }
  if (!strcasecmp(payload, "OFF"))    { setMode(Mode::OFF); return true; }
  if (!strcasecmp(payload, "TOGGLE")) { setMode(mode == Mode::OFF ? Mode::ON : Mode::OFF); return true; }

  // TODO (Л3, завдання 5): JSON {"state":"ON","brightness":40,"effect":"blink"} з будь-якою
  //   підмножиною полів. Спершу перевірити всі поля (state: ON|OFF, brightness: ціле 0..100,
  //   effect: solid|blink|breath), і лише якщо все гаразд — застосувати: яскравість, потім режим.
  //   Помилку — текстом в err (її побачить оператор у <префікс>/reply).
  // Реалізація нижче виконує цю перевірку до зміни стану.
  /*
  // Шаблон:
  // JSON {"state":"ON","brightness":40,"effect":"blink"} з будь-якою
  //   підмножиною полів. Спершу перевірити всі поля (state: ON|OFF, brightness: ціле 0..100,
  //   effect: solid|blink|breath), і лише якщо все гаразд — застосувати: яскравість, потім режим.
  //   Помилку — текстом в err (її побачить оператор у <префікс>/reply).
  */
  JsonDocument d;
  DeserializationError e = deserializeJson(d, payload);
  if (e || !d.is<JsonObject>() || d.size() == 0) {
    snprintf(err, errLen, "expected ON, OFF, TOGGLE or JSON");
    return false;
  }
  Mode nextMode = mode;
  float nextBrightness = brightness;
  if (!d["state"].isNull()) {
    if (!d["state"].is<const char*>()) {
      snprintf(err, errLen, "state: ON|OFF");
      return false;
    }
    const char* s = d["state"];
    if (!strcasecmp(s, "OFF")) nextMode = Mode::OFF;
    else if (!strcasecmp(s, "ON")) { if (nextMode == Mode::OFF) nextMode = Mode::ON; }
    else { snprintf(err, errLen, "state: ON|OFF"); return false; }
  }
  if (!d["brightness"].isNull()) {
    if (!d["brightness"].is<int>() || d["brightness"].as<int>() < 0 || d["brightness"].as<int>() > 100) {
      snprintf(err, errLen, "brightness: integer 0..100"); return false;
    } else nextBrightness = d["brightness"].as<int>();
  }
  if (!d["effect"].isNull()) {
    if (!d["effect"].is<const char*>()) {
      snprintf(err, errLen, "effect: solid|blink|breath");
      return false;
    }
    const char* effect = d["effect"];
    if (!strcasecmp(effect, "solid")) nextMode = nextMode == Mode::OFF ? Mode::ON : Mode::ON;
    else if (!strcasecmp(effect, "blink")) nextMode = Mode::BLINK;
    else if (!strcasecmp(effect, "breath")) nextMode = Mode::BREATH;
    else { snprintf(err, errLen, "effect: solid|blink|breath"); return false; }
  }
  setBrightness(nextBrightness, false);
  setMode(nextMode);
  return true;
}

// ---------- Автомат станів ----------
static void publishFsm() {
  if (!mqttOnline()) return;             // після підключення стан опублікує syncAll()
  JsonDocument d;
  fsmToJson(d);
  char buf[256];
  serializeJson(d, buf, sizeof(buf));
  mqttPublish("fsm/state", buf, true);
}

// "команда [аргумент]" — з MQTT (fsm/set) або з Serial (fsm …)
static bool fsmText(const char* text, char* err, size_t errLen) {
  char buf[48];
  strlcpy(buf, text, sizeof(buf));
  char* cmd = strtok(buf, " ");
  char* arg = strtok(nullptr, " ");
  if (fsmCommand(cmd, arg)) return true;
  snprintf(err, errLen, "%s", fsmLastError());
  Serial.printf("[L3] FSM: ERROR %s\r\n", fsmLastError());
  return false;
}

// ---------- Конфігурація (config/set) ----------
static uint32_t telemetryS = TELEMETRY_S;
// TODO (Л3, завдання 5): змінні для додаткового параметра вашого варіанта (EXTRA_PARAM, табл. 3.22).
static char deviceName[21] = STUDENT_PREFIX;

// Поточна конфігурація — вміст <префікс>/config/state.
// Конфігурація містить параметр сценарію та додатковий параметр name.
static void configToJson(JsonDocument& d) {
  d["telemetry_s"] = telemetryS;
  // TODO (Л3, завдання 5): додати параметр сценарію (fsmParamName() / fsmParam()) і додатковий параметр.
  d[fsmParamName()] = fsmParam();
  d["name"] = deviceName;
}

static bool intIn(JsonVariantConst v, int lo, int hi) {
  return v.is<int>() && v.as<int>() >= lo && v.as<int>() <= hi;
}

// Перевіряє один ключ. Повертає false і текст помилки, якщо ключ невідомий або значення погане.
static bool configCheck(const char* k, JsonVariantConst v, char* err, size_t errLen) {
  if (!strcmp(k, "telemetry_s")) {
    if (intIn(v, 5, 3600)) return true;
    snprintf(err, errLen, "telemetry_s: integer 5..3600");
  // TODO (Л3, завдання 5): параметр сценарію (межі — fsmParamMin() / fsmParamMax())
  //   і додатковий параметр варіанта (табл. 3.22).
  } else if (!strcmp(k, fsmParamName())) {
    if (intIn(v, fsmParamMin(), fsmParamMax())) return true;
    snprintf(err, errLen, "%s: integer %d..%d", k, fsmParamMin(), fsmParamMax());
  } else if (!strcmp(k, "name")) {
    const char* s = v.as<const char*>();
    bool ok = s && strlen(s) >= 1 && strlen(s) <= 20;
    for (size_t i = 0; ok && s[i]; i++)
      ok = isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '_';
    if (ok) return true;
    snprintf(err, errLen, "name: 1..20 [A-Za-z0-9_-]");
  } else {
    snprintf(err, errLen, "unknown key %.24s", k);
  }
  return false;
}

// Застосовує один уже перевірений ключ.
static void configSetKey(const char* k, JsonVariantConst v) {
  if (!strcmp(k, "telemetry_s")) telemetryS = v.as<int>();
  // TODO (Л3, завдання 5): решта ключів.
  else if (!strcmp(k, fsmParamName())) fsmSetParam(v.as<int>());
  else if (!strcmp(k, "name")) strlcpy(deviceName, v.as<const char*>(), sizeof(deviceName));
}

static void publishConfig() {
  if (!mqttOnline()) return;
  JsonDocument d;
  configToJson(d);
  char buf[160];
  serializeJson(d, buf, sizeof(buf));
  mqttPublish("config/state", buf, true);
}

static void pushConfig();                // робота №5: знімок конфігурації для сторінки (нижче)

// Усе або нічого: спершу перевіряємо всі ключі, і лише тоді застосовуємо.
// Робота №5: restoring — відновлення з NVS під час старту (те саме «все або нічого»: зіпсований
// або застарілий запис не застосовується частково, а відкидається повністю).
static bool configApply(const char* json, char* err, size_t errLen, bool restoring = false) {
  JsonDocument d;
  DeserializationError e = deserializeJson(d, json);
  if (e) snprintf(err, errLen, "json %s", e.c_str());
  else if (!d.is<JsonObject>() || d.size() == 0) snprintf(err, errLen, "expected non-empty object");
  if (!e && d.is<JsonObject>() && d.size() > 0) {
    bool ok = true;
    for (JsonPairConst kv : d.as<JsonObjectConst>()) {
      if (!configCheck(kv.key().c_str(), kv.value(), err, errLen)) { ok = false; break; }
    }
    if (ok) {
      for (JsonPairConst kv : d.as<JsonObjectConst>()) configSetKey(kv.key().c_str(), kv.value());
      JsonDocument out;
      configToJson(out);
      char buf[160];
      serializeJson(out, buf, sizeof(buf));
      if (restoring) {
        Serial.printf("NVS: RESTORE config %s\r\n", buf);
        return true;
      }
      Serial.printf("[L3] CONFIG: OK %s\r\n", buf);
      publishConfig();
      storeSaveConfig(buf);                // робота №5: конфігурація переживає перезапуск
      evlogAdd("CFG", "%s", json);
      pushConfig();
      return true;
    }
  }
  Serial.printf(restoring ? "NVS: RESTORE config REJECTED %s\r\n" : "[L3] CONFIG: ERROR %s\r\n", err);
  return false;
}

// ---------- Телеметрія і відомості про пристрій ----------
static uint32_t telemetrySeq = 0;
static uint32_t lastTelemetry = 0;
[[maybe_unused]] static float lastSentSensor = NAN;   // для report = change (EXTRA_PARAM 3)
static bool bufferFullReported = false;  // робота №5: «буфер заповнено» — у журнал один раз за обрив

// до сотих: 23.4567 → 23.46 (у телеметрії більше знаків не потрібно)
[[maybe_unused]] static double round2(float v) { return lround(v * 100.0) / 100.0; }

static void publishTelemetry() {
  JsonDocument d;
  ApiResult a;
  netApi(a);
  HeapInfo h;
  healthHeap(h);
  MqttStats ms;
  mqttStats(ms);
  struct tm t;
  char ts[24] = "";
  if (netLocalTime(t)) strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &t);

  d["seq"] = ++telemetrySeq;             // пропуски в seq = втрачені повідомлення (QoS 0!)
  d["uptime"] = uptimeMs() / 1000;
  // TODO (Л3, завдання 3): решта полів телеметрії — таблиця 3.29 методички
  //   (student, time, rssi, led, bright, fsm, sensor, api, heap, heapMin, wifiLost, mqttLost
  //   і name, якщо це ваш додатковий параметр). Значень, яких ще немає, — null, а не 0.
  d["student"] = STUDENT_PREFIX;
  d["name"] = deviceName;
  d["time"] = ts[0] ? ts : nullptr;
  if (netOnline()) d["rssi"] = netRssi();
  else             d["rssi"] = nullptr;
  d["led"] = MODE_NAMES[(int)mode];
  d["bright"] = (int)lroundf(brightness);
  d["fsm"] = fsmStateName();
  d["sensor"] = sensorValid() ? sensorValue() : NAN;
  d["api"] = a.valid ? a.value : NAN;
  d["heap"] = h.freeBytes;
  d["heapMin"] = h.minFree;
  d["wifiLost"] = netReconnects();
  d["mqttLost"] = ms.losses;

  // Л4, завдання 4: поле api_at (KIT_FETCH) — не в наборі варіанта 20 (HA_KIT 1).

  char buf[512];
  size_t n = serializeJson(d, buf, sizeof(buf));
  bool ok = n < sizeof(buf) - 1 && mqttPublish("telemetry", buf, false);
  if (ok) {
    Serial.printf("[L3] TELEMETRY: seq=%lu bytes=%u OK\r\n", (unsigned long)telemetrySeq, (unsigned)n);
  } else {
    // Робота №5: зв'язку немає (або черга повна) — запис не губиться, а йде в офлайн-буфер
    BacklogRec r = {};
    r.seq = telemetrySeq;
    r.ts = netTimeValid() ? (uint32_t)time(nullptr) : 0;
    r.up = uptimeMs() / 1000;
    r.boot = (uint16_t)storeBoots();
    r.led = (uint8_t)mode;
    r.bright = (uint8_t)lroundf(brightness);
    r.fsm = fsmStateIndex() - 1;
    r.flags = (sensorValid() ? 1 : 0) | (a.valid ? 2 : 0);
    r.sensor = sensorValue();
    r.api = a.value;
    bool kept = backlogPush(r);
    Serial.printf("[L3] TELEMETRY: seq=%lu bytes=%u %s n=%u\r\n", (unsigned long)telemetrySeq, (unsigned)n,
                  kept ? "BUFFERED" : "DROPPED", backlogCount());
    if (!bufferFullReported && (backlogCount() == BACKLOG_SIZE || !kept)) {   // один раз за обрив
      bufferFullReported = true;
      Serial.printf("BUFFER: FULL policy=%s size=%d\r\n", backlogPolicyName(), BACKLOG_SIZE);
      evlogAdd("BUF", "full policy=%s", backlogPolicyName());
    }
  }
  lastTelemetry = millis();
  if (sensorValid()) lastSentSensor = sensorValue();
}

// Час беремо свіжий: `now` із початку loop() може бути старшим за lastTelemetry,
// якщо телеметрію вже відправили в цьому проході, — і різниця «перекрутилася б» через нуль.
static void checkTelemetry() {
  uint32_t now = millis();
  if (now - lastTelemetry >= telemetryS * 1000UL) { publishTelemetry(); return; }
  // TODO (Л3, завдання 5): для EXTRA_PARAM 3 (report = change) — ще й при зміні датчика
  //   на reportDelta і більше, але не частіше ніж раз на 2 с.
  // Для EXTRA_PARAM 3 тут додавався б звіт при зміні датчика; у варіанті 20 використовується name.
  //   на reportDelta і більше, але не частіше ніж раз на 2 с.
}

// Відомості, що не змінюються під час роботи: публікуються один раз після підключення (retained).
static void publishInfo() {
  JsonDocument d;
  d["prefix"] = STUDENT_PREFIX;
  d["fw"] = "lab5";
  d["kit"] = HA_KIT;
  d["automation"] = AUTOMATION;
  d["discovery"] = haDiscoveryPrefix();
  // робота №5
  d["boots"] = storeBoots();
  d["web"] = haWebUrl();
  d["live"] = webLiveName();
  d["log"] = evlogFormatName();
  d["widget"] = widgetName();
  d["buffer"] = backlogPolicyName();
  // TODO (Л3, завдання 3): решта полів — таблиця 3.30 методички (student, variant, board, target,
  //   scenario, delivery, policy, reset, ip, client).
  d["student"] = STUDENT_NAME;
  d["variant"] = VARIANT_NO;
  d["board"] = BOARD_SHORT;
  d["target"] = BUILD_TARGET;
  d["scenario"] = fsmScenarioName();
  d["delivery"] = DELIVERY;
  d["policy"] = LINK_POLICY;
  d["reset"] = healthResetReason();
  d["ip"] = netIp();
  d["client"] = mqttClientId();
  char buf[512];
  serializeJson(d, buf, sizeof(buf));
  mqttPublish("info", buf, true);
}

// ====================== Робота №4: Home Assistant ======================

// Жест — подія для сутності event: {"event_type":"click"}. Не retained: подія, а не стан.
static void publishGesture(Gesture g) {
  // CLICK → "click", DOUBLE → "double", LONG → "long"; HOLD і LONG_END — не події для HA.
  const char* type = nullptr;
  switch (g) {
    case Gesture::CLICK:  type = "click";  break;
    case Gesture::DOUBLE: type = "double"; break;
    case Gesture::LONG:   type = "long";   break;
    default: return;
  }
  if (!mqttOnline()) return;
  JsonDocument d;
  d["event_type"] = type;
  char buf[48];
  serializeJson(d, buf, sizeof(buf));
  mqttPublish("button/event", buf, false);
}

// Стан сутностей набору — retained, при кожній зміні з будь-якого джерела (HA, Serial, кнопка).
static void publishKit(bool force) {
  // Набір 1 (варіант 20): screen/state — ON | OFF, page/state — auto | 1…4. Retained; публікуємо, лише
  // якщо значення змінилось (з HA, Serial чи кнопки) або force (після Discovery).
  if (!mqttOnline()) return;             // після підключення стан опублікує syncAll()
#if KIT_SCREEN
  static int8_t lastScreen = -1;
  int8_t scr = screenEnabled() ? 1 : 0;
  if ((force || scr != lastScreen) && mqttPublish("screen/state", scr ? "ON" : "OFF", true)) lastScreen = scr;
#endif
#if KIT_PAGE
  static int8_t lastPage = -2;           // -1 — auto, 1…4 — сторінка; -2 — ще не публікували
  int8_t pg = screenPageSetting();
  if (force || pg != lastPage) {
    char pb[8];
    if (pg > 0) snprintf(pb, sizeof(pb), "%d", pg); else strlcpy(pb, "auto", sizeof(pb));
    if (mqttPublish("page/state", pb, true)) lastPage = pg;
  }
#endif
  (void)force;
}

// Після Discovery (і після перезапуску HA): повний стан пристрою, щоб HA не чекав змін.
// Після кожного (пере)підключення: повний стан пристрою, щоб підписники не чекали змін.
static void syncAll(uint32_t now) {
  publishInfo();
  publishLed(now, true);
  publishFsm();
  publishConfig();
  publishKit(true);
  publishTelemetry();
  Serial.println("[L4] HA: SYNC");
}

static void printPage() {
  if (screenPageSetting() > 0) Serial.printf("[L2] PAGE: %d\r\n", screenPageSetting());
  else                         Serial.println("[L2] PAGE: AUTO");
}

// Чи це топік команди сутності набору (screen/set, page/set, lock/set)?
static bool kitTopic(const char* topic) {
  return (KIT_SCREEN && !strcmp(topic, "screen/set")) || (KIT_PAGE && !strcmp(topic, "page/set")) ||
         (KIT_LOCK && !strcmp(topic, "lock/set"));
}

// Команди сутностей набору: ON | OFF для перемикачів, auto | 1…4 для сторінки.
static bool kitCommand(const char* topic, const char* p, char* err, size_t errLen) {
  // Набір 1 (варіант 20): екран і сторінка. Неправильне значення — текст в err і false (оператор бачить reply).
#if KIT_SCREEN
  if (!strcmp(topic, "screen/set")) {
    if (!strcasecmp(p, "ON") || !strcasecmp(p, "OFF")) {
      screenSetEnabled(!strcasecmp(p, "ON"));
      Serial.printf("[L2] SCREEN: %s\r\n", screenEnabled() ? "ON" : "OFF");
      return true;
    }
    snprintf(err, errLen, "expected ON or OFF");
    return false;
  }
#endif
#if KIT_PAGE
  if (!strcmp(topic, "page/set")) {
    if (!strcasecmp(p, "auto")) {
      screenSetPage(-1);
      printPage();
      return true;
    }
    char* end = nullptr;
    long n = strtol(p, &end, 10);
    if (*p && end && *end == '\0' && n >= 1 && n <= screenPages()) {
      screenSetPage((int8_t)n);
      printPage();
      return true;
    }
    snprintf(err, errLen, "expected auto or 1..%u", (unsigned)screenPages());
    return false;
  }
#endif
  (void)topic; (void)p;
  snprintf(err, errLen, "unknown kit topic");
  return false;
}

// ---------- Вхідні повідомлення MQTT ----------
static uint32_t restartAt = 0;           // відкладений перезапуск (після відповіді)

static void reply(const char* to, bool ok, const char* err) {
  JsonDocument d;
  d["to"] = to;
  d["ok"] = ok;
  if (!ok) d["error"] = err;
  char buf[160];
  serializeJson(d, buf, sizeof(buf));
  mqttPublish("reply", buf, false);
}

// cmd: службові команди оператора
static bool serviceCommand(const char* p, char* err, size_t errLen) {
  if (!strcmp(p, "ping")) return true;
  if (!strcmp(p, "telemetry")) { publishTelemetry(); return true; }
  if (!strcmp(p, "restart")) {
    mqttPublish("status", "offline", true);   // чесно попередити: зникаємо навмисно
    evlogAdd("SYS", "restart (cmd)");
    restartAt = millis();
    return true;
  }
  // Л4, завдання 4: команда "fetch" (KIT_FETCH) — не в наборі варіанта 20 (HA_KIT 1).
  snprintf(err, errLen, "unknown: ping | telemetry | restart");
  return false;
}

// Робота №5: одна точка входу для команд з усіх джерел — MQTT, REST і WebSocket.
// Команда однаково перевіряється і виконується, звідки б не прийшла; відрізняється лише, куди відповідь.
static bool lab5Command(const char* topic, const char* payload, char* err, size_t errLen, bool& handled);

static bool dispatch(const char* topic, const char* payload, char* err, size_t errLen) {
  if (kitTopic(topic)) return kitCommand(topic, payload, err, errLen);
  if (!strcmp(topic, "led/set")) {
    bool ok = ledCommand(payload, err, errLen);
    if (!ok) Serial.printf("[L1] LED: ERROR %s\r\n", err);
    return ok;
  }
  if (!strcmp(topic, "fsm/set")) return fsmText(payload, err, errLen);
  if (!strcmp(topic, "config/set")) return configApply(payload, err, errLen);
  if (!strcmp(topic, "cmd")) return serviceCommand(payload, err, errLen);
  bool handled = false;
  bool ok = lab5Command(topic, payload, err, errLen, handled);   // брокер, журнал, віджет
  if (handled) return ok;
  snprintf(err, errLen, "unknown topic");
  return false;
}

static void handleMqtt() {
  MqttMsg m;
  while (mqttNextMessage(m)) {
    Serial.printf("[L3] MQTT: RX %s %s\r\n", m.topic, m.payload);
    if (!strcmp(m.topic, "homeassistant/status")) {   // birth / will самого HA — не команда, без reply
      haStatus(m.payload);
      continue;
    }
    if (!m.payload[0]) continue;          // порожнє повідомлення — хтось видалив retained, це не команда
    char err[64] = "";
    bool ok = dispatch(m.topic, m.payload, err, sizeof(err));
    evlogAdd("MQTT", "%s %.20s %s", m.topic, m.payload, ok ? "ok" : err);   // журнал: хто і що змінив
    reply(m.topic, ok, err);
  }
}

// Події задачі mqtt — у журнал; зміна зв'язку — автомату (політика втрати зв'язку).
[[maybe_unused]] static bool failLogged = false;   // робота №5: невдалі спроби підключення — у журнал подій один раз
static bool synced = false;              // робота №5: після підключення вже був HA: SYNC

static void reportMqtt(uint32_t now) {
  MqttEvent e;
  MqttStats s;
  while (mqttNextEvent(e)) {
    switch (e.type) {
      case MqttEventType::CONNECTING:
        Serial.printf("[L3] MQTT: CONNECTING %s:%u id=%s\r\n", mqttHost(), mqttPort(), mqttClientId());
        break;
      case MqttEventType::CONNECTED:
        Serial.printf("[L3] MQTT: OK t=%dms qos=%u session=%s\r\n", e.code, mqttSubQos(),
                      mqttCleanSession() ? "clean" : "persistent");
        evlogAdd("MQTT", "connected %s:%u", mqttHost(), mqttPort());   // робота №5: подія в журнал (LittleFS)
        failLogged = false;                // наступна серія невдач — знову з першої події в журналі
        haAnnounce();                      // робота №4: спершу Discovery, стан — після нього (haTakeSync)
        break;
      case MqttEventType::FAILED:
        Serial.printf("[L3] MQTT: FAIL rc=%d retry=%lums\r\n", e.code, (unsigned long)e.retryMs);
        // TODO (Л5, завдання 3): подія "fail rc=<код> <брокер>" у журнал — лише першу в серії спроб
        //   (failLogged; скидається після підключення), інакше при недоступному брокері журнал заповниться.
        if (!failLogged) {
          failLogged = true;
          evlogAdd("MQTT", "fail rc=%d %s:%u", e.code, mqttHost(), mqttPort());
        }
        break;
      case MqttEventType::LOST:
        mqttStats(s);
        Serial.printf("[L3] MQTT: LOST rc=%d n=%lu\r\n", e.code, (unsigned long)s.losses);
        // TODO (Л5, завдання 3): подія "lost rc=<код> n=<обривів>" у журнал.
        evlogAdd("MQTT", "lost rc=%d n=%lu", e.code, (unsigned long)s.losses);
        synced = false;                    // робота №5: буфер пересилаємо лише після нового HA: SYNC
        break;
    }
  }
  static bool wasUp = false;
  bool up = mqttOnline();
  if (up != wasUp) {
    wasUp = up;
    fsmLink(up, now);
  }
}

// ====================== Робота №5: збереження стану, журнал, веб-інтерфейс, офлайн-буфер ======================

// ---------- Брокер: задається дистанційно і зберігається в NVS (перепрошивати не треба) ----------
static char brokerHost[48] = MQTT_HOST;
static uint16_t brokerPort = MQTT_PORT;
static uint32_t brokerSwitchAt = 0;      // перемкнути трохи згодом: відповідь має піти ще старим з'єднанням
static uint32_t factoryAt = 0;           // фабричне скидання — після відповіді

static bool validHost(const char* h) {
  size_t n = strlen(h);
  if (n < 1 || n >= sizeof(brokerHost)) return false;
  for (size_t i = 0; i < n; i++)
    if (!isalnum((unsigned char)h[i]) && h[i] != '.' && h[i] != '-') return false;
  return true;
}

// Знімок конфігурації і брокера для сторінки (GET /api/config і живе оновлення "config").
static void pushConfig() {
  JsonDocument d, c;
  configToJson(c);
  d["config"] = c;
  JsonObject b = d["broker"].to<JsonObject>();
  b["host"] = brokerHost;
  b["port"] = brokerPort;
  b["default"] = !strcmp(brokerHost, MQTT_HOST) && brokerPort == MQTT_PORT;
  char buf[320];
  serializeJson(d, buf, sizeof(buf));
  webSetConfig(buf);
  webPush("config", buf);
}

// broker/set: {"host":"test.mosquitto.org","port":1883} або {"host":"default"} — брокер з variant.h.
static bool brokerApply(const char* payload, char* err, size_t errLen) {
  JsonDocument d;
  if (deserializeJson(d, payload) || !d["host"].is<const char*>()) {
    snprintf(err, errLen, "expected {\"host\":\"...\",\"port\":1883}");
    return false;
  }
  const char* host = d["host"];
  bool def = !strcmp(host, "default");
  JsonVariantConst p = d["port"];
  if (!def && !validHost(host)) { snprintf(err, errLen, "host: 1..47 chars A-Z a-z 0-9 . -"); return false; }
  if (!p.isNull() && !intIn(p, 1, 65535)) { snprintf(err, errLen, "port: 1..65535"); return false; }
  strlcpy(brokerHost, def ? MQTT_HOST : host, sizeof(brokerHost));
  brokerPort = def ? MQTT_PORT : (p.isNull() ? 1883 : p.as<int>());
  if (def) storeClearBroker();
  else storeSaveBroker(brokerHost, brokerPort);
  Serial.printf("[L3] BROKER: %s:%u\r\n", brokerHost, brokerPort);
  evlogAdd("CFG", "broker %s:%u", brokerHost, brokerPort);
  brokerSwitchAt = millis();
  pushConfig();
  return true;
}

// ---------- Фабричне скидання: стерти NVS і LittleFS, перезапуститися ----------
static bool factoryRequest(const char* confirm, char* err, size_t errLen) {
  if (strcmp(confirm, "FACTORY")) { snprintf(err, errLen, "confirm: FACTORY"); return false; }
  Serial.println("FACTORY: RESET in 0.5 s");
  factoryAt = millis();
  return true;
}

static void factoryRun() {
  storeErase();                            // NVS: лічильник запусків, світлодіод, брокер, конфігурація
  LittleFS.format();                       // журнал, буфер, файли
  Serial.println("FACTORY: DONE");
  // Свідомий виняток із правила «жодного delay() поза setup()»: за мить перезапуск, тож зупинка loop()
  // нічому не шкодить, а Serial за 100 мс встигає віддати останній рядок.
  delay(100);
  ESP.restart();
}

// ---------- Резервна копія (віджет 5) ----------
#if WEB_WIDGET == 5
// TODO (Л5, завдання 7, віджет 5): копія налаштувань — {"fw":"lab5","prefix":…,"boots":…,
//   "config":{…як config/state…},"broker":{"host","port"},"led":{"mode":"ON","brightness":40}}.
static void backupJson(char* buf, size_t len) {
  snprintf(buf, len, "{\"todo\":true}");
}

// TODO (Л5, завдання 7, віджет 5): відновлення — усе або нічого: спершу перевірити prefix (копія свого пристрою),
//   кожен ключ config (configCheck()), host і port брокера, режим і яскравість світлодіода; лише потім застосувати
//   (configApply(), brokerApply(), якщо брокер інший, setBrightness(), setMode()); рядок "BACKUP: RESTORED".
static bool backupRestore(const char* payload, char* err, size_t errLen) {
  (void)payload;
  snprintf(err, errLen, "TODO");
  return false;
}
#endif

// Команди роботи №5 (з вебу і MQTT): брокер, журнал, фабричне скидання, віджет варіанта.
static bool lab5Command(const char* topic, const char* payload, char* err, size_t errLen, bool& handled) {
  handled = true;
  if (!strcmp(topic, "broker/set")) return brokerApply(payload, err, errLen);
  if (!strcmp(topic, "log/clear")) {
    evlogClear();
    Serial.println("LOG: CLEARED");
    evlogAdd("SYS", "log cleared");
    return true;
  }
#if WEB_WIDGET == 5
  if (!strcmp(topic, "backup/restore")) return backupRestore(payload, err, errLen);
  if (!strcmp(topic, "factory")) return factoryRequest(payload, err, errLen);
#endif
  return widgetCommand(topic, payload, err, errLen, handled);
}

// ---------- Команди з вебу: виконує loop(), відповідь — тому, хто питав ----------
static void handleWeb() {
  WebCmd c;
  while (webNextCommand(c)) {
    const char* via = c.viaSocket ? "ws" : "rest";
#if WEB_WIDGET == 5
    if (!strcmp(c.topic, "backup/get")) {  // дані, а не дія: відповідь — копія налаштувань
      char buf[512];
      backupJson(buf, sizeof(buf));
      webReplyJson(c, 200, buf);
      Serial.printf("WEB: %s %s -> OK\r\n", via, c.topic);
      continue;
    }
#endif
    char err[64] = "";
    bool ok = dispatch(c.topic, c.payload, err, sizeof(err));
    Serial.printf("WEB: %s %s %s -> %s\r\n", via, c.topic, c.payload, ok ? "OK" : err);
    evlogAdd("WEB", "%s %.20s %s", c.topic, c.payload, ok ? "ok" : err);
    webReply(c, ok, err);
  }
}

// ---------- Знімок стану для сторінки ----------
// Той самий принцип, що й UiData для дисплея: loop() збирає все в один JSON, веб-сервер лише віддає його.
static void buildState(JsonDocument& d) {
  ApiResult a;
  netApi(a);
  HeapInfo h;
  healthHeap(h);
  MqttStats ms;
  mqttStats(ms);
  HaStats hs;
  haStats(hs);
  BacklogStats bs;
  backlogStats(bs);
  LogStats ls;
  evlogStats(ls, false);
  WebStats ws;
  webStats(ws);
  JsonObject led = d["led"].to<JsonObject>();
  led["state"] = mode == Mode::OFF ? "OFF" : "ON";
  led["brightness"] = (int)lroundf(brightness);
  led["effect"] = EFFECTS[(int)mode];
  JsonDocument f;
  fsmToJson(f);
  d["fsm"] = f;
  if (sensorValid()) d["sensor"] = round2(sensorValue()); else d["sensor"] = nullptr;
  if (a.valid) d["api"] = round2(a.value); else d["api"] = nullptr;
  char clk[9];
  netClock(clk, sizeof(clk));
  if (netTimeValid()) d["time"] = clk; else d["time"] = nullptr;
  d["uptime"] = uptimeMs() / 1000;
  d["wifi"] = netStateName();
  d["rssi"] = netRssi();
  d["ip"] = netIp();
  d["mqtt"] = mqttStateName(ms.state);
  d["ha"] = haLinkName(hs.ha);
  d["heap"] = h.freeBytes;
  d["heapMin"] = h.minFree;
  d["boots"] = storeBoots();
  d["reset"] = healthResetReason();
  JsonObject b = d["buffer"].to<JsonObject>();
  b["n"] = bs.count;
  b["size"] = bs.capacity;
  b["dropped"] = bs.dropped;
  b["sent"] = bs.sent;
  d["log"]["records"] = ls.records;
  d["web"]["clients"] = ws.clients;
#if KIT_SCREEN || KIT_PAGE || KIT_LOCK
  JsonObject k = d["kit"].to<JsonObject>();
#if KIT_SCREEN
  k["screen"] = screenEnabled() ? "ON" : "OFF";
#endif
#if KIT_PAGE
  if (screenPageSetting() > 0) k["page"] = String(screenPageSetting()); else k["page"] = "auto";
#endif
#if KIT_LOCK
  // TODO (Л5, завдання 4, KIT_LOCK): k["lock"] — "ON" / "OFF" за вашою змінною блокування кнопки (робота №4);
  //   і додайте її в stateSignature(), щоб сторінка оновлювалась одразу.
#endif
#endif
  widgetState(d["widget"].to<JsonObject>());
}

// Що змінюється «подіями» (а не щосекунди): зміна будь-чого з цього — привід оновити сторінку одразу.
static uint32_t stateSignature() {
  uint32_t v[] = { (uint32_t)mode, (uint32_t)lroundf(brightness), fsmStateIndex(), fsmLeftS(),
                   (uint32_t)fsmSafe() | (uint32_t)fsmFrozen() << 1 | (uint32_t)mqttOnline() << 2 |
                   (uint32_t)netOnline() << 3 | (uint32_t)screenEnabled() << 5,
                   (uint32_t)screenPageSetting(), backlogCount() };
  uint32_t hsh = 2166136261u;              // FNV-1a
  for (uint32_t x : v) { hsh ^= x; hsh *= 16777619u; }
  return hsh;
}

// Оновити знімок і розіслати сторінкам: одразу після зміни (не частіше 5 разів на секунду)
// і щонайменше раз на 2 с — для датчика, часу, часу роботи.
static void updateWeb() {
  static uint32_t lastCheck = 0, lastPush = 0, lastSig = 0;
  uint32_t now = millis();
  if (now - lastCheck < 200) return;
  lastCheck = now;
  uint32_t sig = stateSignature();
  if (sig == lastSig && now - lastPush < 2000) return;
  lastSig = sig;
  lastPush = now;
  JsonDocument d;
  buildState(d);
  static char buf[1024];                   // static: не на стеку loop()
  size_t n = serializeJson(d, buf, sizeof(buf));
  if (n >= sizeof(buf) - 1) return;        // не вмістилося — краще пропустити, ніж надіслати обрізаний JSON
  webSetState(buf);
  webPush("state", buf);
}

// Незмінні відомості для сторінки: з них вона будує кнопки автомата і форму налаштувань.
static void buildInfo() {
  JsonDocument d;
  d["prefix"] = STUDENT_PREFIX;
  d["student"] = STUDENT_NAME;
  d["variant"] = VARIANT_NO;
  d["board"] = BOARD_SHORT;
  d["target"] = BUILD_TARGET;
  d["fw"] = "lab5";
  d["live"] = webLiveName();
  d["log"] = evlogFormatName();
  d["widget"] = widgetName();
  d["buffer"] = backlogPolicyName();
  d["object"] = fsmObjectLabel();
  d["scenario"] = fsmScenarioName();
  JsonArray bt = d["buttons"].to<JsonArray>();
  const FsmButton* list;
  uint8_t n = fsmButtons(list);
  bool hasResume = false;
  for (uint8_t i = 0; i < n; i++) {
    JsonObject o = bt.add<JsonObject>();
    o["label"] = list[i].label;
    o["cmd"] = list[i].payload;
    if (!strcmp(list[i].payload, "resume")) hasResume = true;
  }
  if ((LINK_POLICY == 2 || LINK_POLICY == 3) && !hasResume) {
    JsonObject o = bt.add<JsonObject>();
    o["label"] = "Зняти безпечний режим";
    o["cmd"] = "resume";
  }
  JsonObject p = d["param"].to<JsonObject>();
  p["key"] = fsmParamName();
  p["label"] = fsmParamLabel();
  p["unit"] = fsmParamUnit();
  p["min"] = fsmParamMin();
  p["max"] = fsmParamMax();
  d["extra"]["key"] = EXTRA_PARAM == 1 ? "name" : EXTRA_PARAM == 2 ? "api_s" : "report";
  d["sensor"]["label"] = haSensorLabel();
  d["sensor"]["unit"] = haSensorUnit();
  d["api"]["label"] = haApiLabel();
  d["api"]["unit"] = haApiUnit();
  d["kit"]["fetch"] = (bool)KIT_FETCH;
  char buf[1024];
  serializeJson(d, buf, sizeof(buf));
  webSetInfo(buf);
}

// ---------- Офлайн-буфер: переслати накопичене після відновлення зв'язку ----------
static void backlogToJson(const BacklogRec& r, char* buf, size_t len) {
  JsonDocument d;
  d["seq"] = r.seq;
  if (r.ts) {                              // час вимірювання, а не надсилання — для того й буфер
    time_t t = r.ts;
    struct tm g;
    gmtime_r(&t, &g);
    char iso[24];
    strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &g);
    d["ts"] = iso;
  } else {
    d["ts"] = nullptr;
  }
  d["boot"] = r.boot;
  d["up"] = r.up;
  if (r.flags & 1) d["sensor"] = round2(r.sensor); else d["sensor"] = nullptr;
  if (r.flags & 2) d["api"] = round2(r.api); else d["api"] = nullptr;
  d["led"] = MODE_NAMES[r.led & 3];
  d["bright"] = r.bright;
  d["fsm"] = fsmStateNameAt(r.fsm);
  serializeJson(d, buf, len);
}

// TODO (Л5, завдання 6): пересилання офлайн-буфера (п. 5.1.9 методички):
//   * лише коли mqttOnline() і synced (після HA: SYNC — спершу Discovery), не частіше ніж раз на 50 мс
//     і коли в черзі публікації є місце: mqttQueueSpace() > 4 (для відповідей і телеметрії);
//   * найстаріший запис — backlogPeek(), backlogToJson(), mqttPublish("backlog", …, false); прибрати його
//     (backlogPop()) лише тоді, коли mqttPublish() повернув true;
//   * журнал: на початку серії "BACKLOG: START n=<записів>", коли буфер спорожнів — "BACKLOG: DONE n=<переслано>
//     t=<мс>ms" і подія журналу "sent n=…"; тоді ж bufferFullReported = false.
static const uint32_t REPLAY_GAP_MS = 50;      // не частіше 20 записів на секунду
static const UBaseType_t REPLAY_KEEP_FREE = 4;  // стільки місць у черзі публікації лишаємо відповідям і телеметрії

static void replayBacklog() {
  static bool running = false;           // серія пересилання почалась (BACKLOG: START уже надруковано)
  static uint32_t lastSend = 0, startedAt = 0, sentN = 0;
  if (!backlogCount()) { running = false; return; }
  if (!mqttOnline() || !synced) return;  // спершу Discovery і стан (HA: SYNC), потім архів
  uint32_t now = millis();
  if (now - lastSend < REPLAY_GAP_MS) return;
  if (mqttQueueSpace() <= REPLAY_KEEP_FREE) return;
  BacklogRec r;
  if (!backlogPeek(r)) return;
  if (!running) {
    running = true;
    startedAt = now;
    sentN = 0;
    Serial.printf("BACKLOG: START n=%u\r\n", backlogCount());
  }
  char buf[256];
  backlogToJson(r, buf, sizeof(buf));
  lastSend = now;
  if (!mqttPublish("backlog", buf, false)) return;   // не прийняли — запис лишається в буфері до наступної спроби
  backlogPop();                          // прибрати лише те, що справді пішло в чергу публікації
  sentN++;
  if (!backlogCount()) {
    Serial.printf("BACKLOG: DONE n=%lu t=%lums\r\n", (unsigned long)sentN, (unsigned long)(millis() - startedAt));
    evlogAdd("BUF", "sent n=%lu", (unsigned long)sentN);
    bufferFullReported = false;          // наступний обрив — знову «буфер заповнено» в журнал
    running = false;
  }
}

// ---------- Відновлення стану з NVS під час старту ----------
static void restoreFromStore() {
  char json[256];
  char err[64];
  if (storeSafeMode()) {                   // безпечний режим: значення з прошивки, NVS не чіпаємо
    Serial.println("NVS: RESTORE skipped (safe mode)");
    evlogAdd("SYS", "safe mode crashes=%u", storeCrashes());
    return;
  }
  if (storeLoadConfig(json, sizeof(json))) configApply(json, err, sizeof(err), true);
  else Serial.println("NVS: RESTORE config=default");
  uint16_t port;
  if (storeLoadBroker(brokerHost, sizeof(brokerHost), port)) {
    brokerPort = port;
    mqttSetBroker(brokerHost, brokerPort);
    Serial.printf("NVS: RESTORE broker=%s:%u\r\n", brokerHost, brokerPort);
  } else {
    Serial.println("NVS: RESTORE broker=default");
  }
}

static void restoreLed() {
  // Початковий сигнал автомата (у всіх сценаріях — OFF) не застосовуємо: світлодіод має бути таким,
  // яким був до перезапуску. Наступний перехід автомата, як і раніше, задасть свій сигнал.
  LedSignal s;
  fsmTakeLed(s);
  uint8_t m, b;
  if (!storeSafeMode() && storeLoadLed(m, b)) {
    brightness = b;
    setMode((Mode)m);
    Serial.printf("NVS: RESTORE led=%s/%u\r\n", MODE_NAMES[m], b);
  } else {
    setMode(Mode::OFF);
    Serial.println("NVS: RESTORE led=default");
  }
}

// ---------- Переходи автомата — у журнал подій ----------
static void logFsm() {
  static uint8_t last = 0;                 // номер стану, записаний у журнал останнім (0 — ще не було)
  uint8_t cur = fsmStateIndex();
  if (cur == last) return;
  if (last) {
    JsonDocument d;
    fsmToJson(d);
    evlogAdd("FSM", "%s -> %s (%s)", d["prev"].as<const char*>(), d["state"].as<const char*>(),
             d["cause"].as<const char*>());
  }
  last = cur;
}

// ---------- Живі події з інших задач: у журнал (Serial і LittleFS) — з loop() ----------
static void reportWeb() {
  static uint32_t lastFails = 0;
  static int lastClients = -1;
  WebStats s;
  webStats(s);
  if (s.authFails != lastFails) {
    lastFails = s.authFails;
    Serial.printf("WEB: AUTH FAIL ip=%s n=%lu\r\n", s.lastFailIp, (unsigned long)s.authFails);
    evlogAdd("WEB", "auth fail ip=%s", s.lastFailIp);
  }
  if (s.clients != lastClients) {
    lastClients = s.clients;
    Serial.printf("WEB: CLIENTS n=%u\r\n", s.clients);
  }
}

// ---------- Команди через Serial ----------
static void printStatus() {
  HaStats hs;
  haStats(hs);
  ApiResult a;
  netApi(a);
  char clk[9];
  netClock(clk, sizeof(clk));
  Serial.printf("STATUS board=\"%s\" target=%s mode=%s bright=%.0f scheme=%d pattern=%d "
                "pwm=%dHz/%dbit curve=%d duty=%lu/%lu uptime=%lums heap=%lu btnStack=%u "
                "net=%s ip=%s rssi=%d retries=%lu time=%s display=\"%s\" sensor=\"%s\" "
                "%s=%.2f%s errs=%lu api=\"%s\" value=%.4f%s ok=%lu fail=%lu last=%lums netStack=%u "
                "mqtt=%s fsm=%s scenario=%s mqttStack=%u ha=%s kit=%d boots=%lu log=%s widget=%s "
                "buffer=%u live=%s\r\n",
                BOARD_NAME, BUILD_TARGET, MODE_NAMES[(int)mode], brightness, GESTURE_SCHEME, BLINK_PATTERN,
                PWM_FREQ_HZ, PWM_RES_BITS, BRIGHT_CURVE, (unsigned long)ledDuty(), (unsigned long)ledMaxDuty(),
                (unsigned long)uptimeMs(), (unsigned long)ESP.getFreeHeap(), (unsigned)buttonStackFree(),
                netStateName(), netIp(), netRssi(), (unsigned long)netReconnects(), clk,
                screenPart(), sensorPart(),
                sensorName(), sensorValid() ? sensorValue() : NAN, sensorUnit(), (unsigned long)sensorErrors(),
                apiName(), a.valid ? a.value : NAN, apiUnit(),
                (unsigned long)a.okCount, (unsigned long)a.failCount, (unsigned long)a.durationMs,
                (unsigned)netStackFree(),
                mqttOnline() ? "ONLINE" : "OFFLINE", fsmStateName(), fsmScenarioName(),
                (unsigned)mqttStackFree(), haLinkName(hs.ha), HA_KIT, (unsigned long)storeBoots(),
                evlogFormatName(), widgetName(), backlogCount(), webLiveName());
}

static void printNet() {
  Serial.printf("[L2] NET state=%s link=%s ssid=%s ip=%s rssi=%d retries=%lu url=%s\r\n",
                netStateName(), netLinkEnabled() ? "on" : "off", WIFI_SSID, netIp(), netRssi(),
                (unsigned long)netReconnects(), apiUrl());
}

static void printTime() {
  struct tm t;
  char buf[48] = "not synchronized";
  if (netLocalTime(t)) strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z (day %j)", &t);
  Serial.printf("[L2] TIME: %s\r\n", buf);
}

static void printSensor() {
  if (sensorValid()) Serial.printf("[L2] SENSOR: %s=%.2f %s\r\n", sensorName(), sensorValue(), sensorUnit());
  else               Serial.printf("[L2] SENSOR: %s=- errors=%lu\r\n", sensorName(), (unsigned long)sensorErrors());
}

static void printMqtt() {
  MqttStats s;
  mqttStats(s);
  Serial.printf("[L3] MQTT state=%s host=%s:%u id=%s qos=%u session=%s keepalive=%d connects=%lu fails=%lu "
                "losses=%lu rx=%lu tx=%lu dropped=%lu backoff=%lums\r\n",
                mqttStateName(s.state), mqttHost(), mqttPort(), mqttClientId(), mqttSubQos(),
                mqttCleanSession() ? "clean" : "persistent", MQTT_KEEPALIVE_S,
                (unsigned long)s.connects, (unsigned long)s.fails, (unsigned long)s.losses,
                (unsigned long)s.rx, (unsigned long)s.tx, (unsigned long)s.dropped,
                (unsigned long)s.backoffMs);
}

static void printFsm() {
  Serial.printf("[L3] FSM scenario=%s state=%s left=%lus safe=%d frozen=%d policy=%d %s=%d commands=\"%s\"\r\n",
                fsmScenarioName(), fsmStateName(), (unsigned long)fsmLeftS(), fsmSafe(), fsmFrozen(),
                LINK_POLICY, fsmParamName(), fsmParam(), fsmCommandList());
}

static void printHa() {
  HaStats h;
  haStats(h);
  Serial.printf("[L4] HA prefix=%s ha=%s entities=%u announces=%lu bytes=%lu max=%u t=%lums kit=%d "
                "screen=%d page=%d lock=%d fetch=%d automation=%d\r\n",
                haDiscoveryPrefix(), haLinkName(h.ha), h.entities, (unsigned long)h.announces,
                (unsigned long)h.bytes, h.maxBytes, (unsigned long)h.tookMs, HA_KIT,
                KIT_SCREEN, KIT_PAGE, KIT_LOCK, KIT_FETCH, AUTOMATION);
}

static void printDiag() {
  HeapInfo h;
  healthHeap(h);
  TaskHandle_t web = xTaskGetHandle("async_tcp");   // робота №5: задача веб-сервера (бібліотека AsyncTCP)
  Serial.printf("[L3] DIAG uptime=%lus reset=%s heap=%lu heapMin=%lu maxBlock=%lu loopStack=%u btnStack=%u "
                "fetchStack=%u mqttStack=%u webStack=%u wdt=%ds\r\n",
                (unsigned long)(uptimeMs() / 1000), healthResetReason(), (unsigned long)h.freeBytes,
                (unsigned long)h.minFree, (unsigned long)h.maxBlock,
                (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)buttonStackFree(),
                (unsigned)netStackFree(), (unsigned)mqttStackFree(),
                web ? (unsigned)uxTaskGetStackHighWaterMark(web) : 0, WDT_TIMEOUT_S);
}

// ---------- Робота №5: службові команди ----------
static void printNvs() {
  StoreStats s;
  storeStats(s);
  uint8_t m, b;
  char led[16] = "default";
  if (storeLoadLed(m, b)) snprintf(led, sizeof(led), "%s/%u", MODE_NAMES[m], b);
  char cfg[160] = "default";
  if (!storeLoadConfig(cfg, sizeof(cfg))) strlcpy(cfg, "default", sizeof(cfg));
  Serial.printf("NVS used=%u free=%u total=%u ns=%u writes=%lu skipped=%lu boots=%lu led=%s broker=%s:%u config=%s\r\n",
                s.used, s.free, s.total, s.namespaces, (unsigned long)s.writes, (unsigned long)s.skipped,
                (unsigned long)storeBoots(), led, brokerHost, brokerPort, cfg);
}

static void printLog(int n) {
  if (n <= 0) n = 10;
  evlogTail((uint16_t)min(n, 200), 0, [](const LogRec& r, void*) {
    char t[20];
    evlogTime(r, t, sizeof(t));
    Serial.printf("LOG %lu %s boot=%u up=%lus %s %s\r\n", (unsigned long)r.n, t[0] ? t : "-", r.boot,
                  (unsigned long)r.up, r.src, r.msg);
  }, nullptr);
  LogStats s;
  evlogStats(s, true);
  Serial.printf("LOG format=%s records=%u bytes=%lu added=%lu rotations=%lu last=%lu batches=%lu\r\n",
                evlogFormatName(), s.records, (unsigned long)s.bytes, (unsigned long)s.added, (unsigned long)s.rotations,
                (unsigned long)s.lastN, (unsigned long)s.batches);
}

// Перевірка ротації без очікування: n тестових подій поспіль, з вимірюванням часу запису.
static void logTest(int n) {
  if (n <= 0 || n > 1000) n = 100;
  LogStats a, b;
  evlogStats(a, false);
  uint32_t t0 = millis();
  for (int i = 1; i <= n; i++) {
    evlogAdd("TEST", "event %d of %d", i, n);
    healthFeed();                          // сотні подій — секунди запису: сторожовий таймер не має спрацювати
  }
  evlogFlush();                            // останній неповний пакет — теж на флеш-пам'ять
  uint32_t t = millis() - t0;
  evlogStats(b, false);
  Serial.printf("LOG: TEST n=%d t=%lums per=%luus batches=%lu\r\n", n, (unsigned long)t,
                (unsigned long)(t * 1000UL / n), (unsigned long)(b.batches - a.batches));
}

static void printFs() {
  uint32_t total, used;
  evlogFsInfo(total, used);
  Serial.printf("FS total=%lu used=%lu free=%lu\r\n", (unsigned long)total, (unsigned long)used,
                (unsigned long)(total - used));
  evlogLock();
  File dir = LittleFS.open("/");
  for (File f = dir.openNextFile(); f; f = dir.openNextFile())
    Serial.printf("FS /%s %u\r\n", f.name(), (unsigned)f.size());
  evlogUnlock();
}

static void printWeb() {
  WebStats s;
  webStats(s);
  Serial.printf("WEB live=%s url=%s clients=%u requests=%lu commands=%lu rejected=%lu authFails=%lu pushes=%lu widget=%s\r\n",
                webLiveName(), haWebUrl(), s.clients, (unsigned long)s.requests, (unsigned long)s.commands,
                (unsigned long)s.rejected, (unsigned long)s.authFails, (unsigned long)s.pushes, widgetName());
}

static void printBuffer() {
  BacklogStats s;
  backlogStats(s);
  Serial.printf("BUFFER policy=%s n=%u size=%u pushed=%lu sent=%lu dropped=%lu stride=%u\r\n", backlogPolicyName(),
                s.count, s.capacity, (unsigned long)s.pushed, (unsigned long)s.sent, (unsigned long)s.dropped, s.stride);
}


static void handleCommand(char* line) {
  // перше слово — команда, решта рядка — аргумент (у config це JSON із пробілами)
  while (*line == ' ' || *line == '\t') line++;
  char* arg = line;
  while (*arg && *arg != ' ' && *arg != '\t') arg++;
  if (arg) {
    if (*arg) *arg++ = '\0';
    while (*arg == ' ' || *arg == '\t') arg++;
    if (!*arg) arg = nullptr;
  }
  const char* cmd = line;
  if (!*cmd) return;
  char err[64] = "";

  if (!strcmp(cmd, "help")) {
    Serial.println("Команди: help | status | mode <off|on|blink|breath> | bright <0..100>");
    Serial.println("         net [on|off] | time | sensor | fetch | page <1..4|auto> | screen <on|off>");
    Serial.println("         mqtt | pub | broker <host> [port] | broker default");
    Serial.println("         fsm [команда] | config [JSON] | diag | hang | restart");
    Serial.println("         nvs | nvs config <JSON> | log [n] | log clear | log test <n> | fs | web | buffer | factory");
    Serial.println("         ha | ha list | ha announce | ha clear | press <click|double|long>");
    Serial.printf("Автомат %s: %s\r\n", fsmScenarioName(), fsmCommandList());
  } else if (!strcmp(cmd, "status")) {
    printStatus();
  } else if (!strcmp(cmd, "net")) {
    if (arg) {
      netSetLink(!strcasecmp(arg, "on"));
      Serial.printf("[L2] NET: LINK %s\r\n", netLinkEnabled() ? "ON" : "OFF");
    } else {
      printNet();
    }
  } else if (!strcmp(cmd, "time")) {
    printTime();
  } else if (!strcmp(cmd, "sensor")) {
    printSensor();
  } else if (!strcmp(cmd, "fetch")) {
    netFetchNow();
    Serial.println("[L2] API: REQUESTED");
  } else if (!strcmp(cmd, "page") && arg) {
    screenSetPage(!strcasecmp(arg, "auto") ? -1 : (int8_t)atoi(arg));
    if (screenPageSetting() > 0) Serial.printf("[L2] PAGE: %d\r\n", screenPageSetting());
    else                         Serial.println("[L2] PAGE: AUTO");
  } else if (!strcmp(cmd, "screen") && arg) {
    screenSetEnabled(!strcasecmp(arg, "on"));
    Serial.printf("[L2] SCREEN: %s\r\n", screenEnabled() ? "ON" : "OFF");
  } else if (!strcmp(cmd, "mode") && arg) {
    for (int i = 0; i < 4; i++) {
      if (!strcasecmp(arg, MODE_NAMES[i])) { setMode((Mode)i); return; }
    }
    Serial.println("ERROR: невідомий режим");
  } else if (!strcmp(cmd, "bright") && arg) {
    setBrightness(atof(arg));
  } else if (!strcmp(cmd, "mqtt")) {
    printMqtt();
  } else if (!strcmp(cmd, "pub")) {
    publishTelemetry();
  } else if (!strcmp(cmd, "broker") && arg) {   // робота №5: той самий broker/set — зберігається в NVS
    char host[48];
    strlcpy(host, arg, sizeof(host));
    char* p = strchr(host, ' ');
    int port = MQTT_PORT;
    if (p) { *p = '\0'; port = atoi(p + 1); }
    JsonDocument d;
    d["host"] = host;
    d["port"] = port;
    char buf[96];
    serializeJson(d, buf, sizeof(buf));
    if (!brokerApply(buf, err, sizeof(err))) Serial.printf("[L3] BROKER: ERROR %s\r\n", err);
  } else if (!strcmp(cmd, "fsm")) {
    if (arg) fsmText(arg, err, sizeof(err));
    else printFsm();
  } else if (!strcmp(cmd, "config")) {
    if (arg) {
      configApply(arg, err, sizeof(err));
    } else {
      JsonDocument d;
      configToJson(d);
      char buf[160];
      serializeJson(d, buf, sizeof(buf));
      Serial.printf("[L3] CONFIG %s\r\n", buf);
    }
  } else if (!strcmp(cmd, "press") && arg) {    // робота №4: жест без кнопки — для перевірки автоматизацій
    if (!strcmp(arg, "click"))       onGesture(Gesture::CLICK);
    else if (!strcmp(arg, "double")) onGesture(Gesture::DOUBLE);
    else if (!strcmp(arg, "long"))   onGesture(Gesture::LONG);
    else Serial.println("ERROR: press click|double|long");
  } else if (!strcmp(cmd, "ha")) {
    if (!arg) printHa();
    else if (!strcmp(arg, "list")) haList();
    else if (!strcmp(arg, "announce")) haAnnounce();
    else if (!strcmp(arg, "clear")) haClear();
    else Serial.println("ERROR: ha [list|announce|clear]");
  } else if (!strcmp(cmd, "diag")) {
    printDiag();
  } else if (!strcmp(cmd, "nvs")) {             // робота №5
    if (arg && !strncmp(arg, "config ", 7)) {     // імітація запису від старої прошивки: без перевірки
      storeSaveConfig(arg + 7);
    } else {
      printNvs();
    }
  } else if (!strcmp(cmd, "log")) {
    if (!arg) printLog(10);
    else if (!strcmp(arg, "clear")) dispatch("log/clear", "", err, sizeof(err));
    else if (!strncmp(arg, "test", 4)) logTest(atoi(arg + 4));
    else printLog(atoi(arg));
  } else if (!strcmp(cmd, "fs")) {
    printFs();
  } else if (!strcmp(cmd, "web")) {
    printWeb();
  } else if (!strcmp(cmd, "buffer")) {
    printBuffer();
  } else if (!strcmp(cmd, "factory")) {
    factoryRequest("FACTORY", err, sizeof(err));
  } else if (!strcmp(cmd, "hang")) {
    healthHang();
  } else if (!strcmp(cmd, "restart")) {
    Serial.println("[L3] RESTART");
    evlogAdd("SYS", "restart (serial)");
    mqttPublish("status", "offline", true);
    restartAt = millis();
  } else {
    Serial.println("ERROR: невідома команда, введіть help");
  }
}

// Неблокуюче читання рядка: символи накопичуються, команда виконується після '\n'.
static void pollSerial() {
  static char buf[192];                  // робота №3: довші рядки для config {JSON}
  static uint8_t len = 0;
  while (Serial.available()) {
    char c = Serial.read();
    // Різні Serial Monitor використовують LF, CR або CRLF.
    if (c == '\r' || c == '\n') {
      if (len > 0) {
        buf[len] = '\0';
        handleCommand(buf);
        len = 0;
      }
    }
    else if (len < sizeof(buf) - 1) buf[len++] = c;
  }
}

// ---------- setup / loop ----------
void setup() {
  Serial.begin(115200);
  bootMs = millis();                     // робота №4: відлік часу роботи
  delay(500);   // єдина затримка: даємо USB-Serial піднятися (лише під час старту)
  Serial.println();
  Serial.println("=== ПТІР · Лабораторна робота №5 ===");
  Serial.printf("Студент: %s | префікс: %s | варіант: %d\r\n", STUDENT_NAME, STUDENT_PREFIX, VARIANT_NO);
  if (!strcmp(STUDENT_PREFIX, "prizvyshche0101"))   // дані студента ще не заповнено
    Serial.println("УВАГА: задайте STUDENT_NAME і STUDENT_PREFIX у variant.h");
  Serial.printf("Плата: %s (%s) | чип: %s rev %d | ядро Arduino %d.%d.%d\r\n", BOARD_NAME, BUILD_TARGET,
                ESP.getChipModel(), ESP.getChipRevision(),
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  Serial.printf("[L1] Варіант: схема жестів %d, патерн %d, ШІМ %d Гц/%d біт, крива %d\r\n",
                GESTURE_SCHEME, BLINK_PATTERN, PWM_FREQ_HZ, PWM_RES_BITS, BRIGHT_CURVE);
  Serial.printf("[L2] Варіант: дисплей %d, датчик %d, джерело %d (період %d с), помилка %d\r\n",
                DISPLAY_TYPE, SENSOR_TYPE, API_SOURCE, API_PERIOD_S, FAIL_POLICY);
  Serial.printf("[L3] Варіант: сценарій %d, доставка %d, політика %d, параметр %d, телеметрія %d с\r\n",
                SCENARIO, DELIVERY, LINK_POLICY, EXTRA_PARAM, TELEMETRY_S);
  Serial.printf("[L4] Варіант: набір сутностей %d, автоматизація %d, Discovery %s\r\n", HA_KIT, AUTOMATION,
                haDiscoveryPrefix());
  Serial.printf("[L5] Варіант: живі оновлення %d, журнал %d, віджет %d, буфер %d × %d\r\n", LIVE_MODE, EVLOG_FORMAT,
                WEB_WIDGET, BACKLOG_POLICY, BACKLOG_SIZE);
  netSetTimezone();                      // робота №5: місцевий час у журналі — з першої події
  healthBegin();                         // першим: причина скидання і сторожовий таймер

  // робота №5: енергонезалежна пам'ять — до всього, що від неї залежить
  // NVS: лічильник запусків +1; аварійний попередній запуск (паніка, сторожові таймери) — рахується окремо
  const char* rr = healthResetReason();
  storeBegin(!strcmp(rr, "PANIC") || !strcmp(rr, "TASK_WDT") || !strcmp(rr, "INT_WDT") || !strcmp(rr, "WDT"));
  evlogBegin(storeBoots(), bootMs);      // LittleFS: журнал подій
  evlogAdd("BOOT", "n=%lu reason=%s", (unsigned long)storeBoots(), healthResetReason());

  ledBegin();
  buttonBegin();

  bool screenOk = screenBegin();
  Serial.printf("[L2] DISPLAY: %s %s\r\n", screenPart(), screenOk ? "OK" : "FAIL");
  sensorBegin();
  Serial.printf("[L2] SENSOR: %s %s (%s, %s)\r\n", sensorPart(), "init", sensorName(), sensorUnit());
  netBegin();
  Serial.printf("[L2] API: %s <%s>\r\n", apiName(), apiUrl());
  restoreFromStore();                    // робота №5: конфігурація і брокер з NVS — до запуску задачі mqtt
  backlogBegin();
  fsmBegin();
  // робота №4: ще кілька топіків команд — до запуску задачі mqtt
  mqttAddSubscription("homeassistant/status");   // birth / will самого HA
#if KIT_SCREEN
  mqttAddSubscription("screen/set");
#endif
#if KIT_PAGE
  mqttAddSubscription("page/set");
#endif
#if KIT_LOCK
  mqttAddSubscription("lock/set");
#endif
  mqttAddSubscription("broker/set");     // робота №5: адреса брокера — дистанційно
  mqttBegin();

  webBegin();                            // робота №5: сервер слухає порт 80; Wi-Fi підключиться пізніше
  widgetBegin();
  restoreLed();                          // робота №5: світлодіод — як до перезапуску
  buildInfo();
  pushConfig();
  Serial.println("READY");
}

// ---------- Журнал подій мережі, датчика і запитів ----------
static void reportSensor() {
  static uint32_t lastLog = 0;
  static bool wasValid = false;
  uint32_t now = millis();
  // Журнал раз на SENSOR_LOG_MS, а також одразу після зміни справності датчика.
  const uint32_t SENSOR_LOG_MS = 10000;
  if (sensorValid() != wasValid || now - lastLog >= SENSOR_LOG_MS) {
    wasValid = sensorValid();
    lastLog = now;
    if (wasValid) Serial.printf("[L2] SENSOR: %s=%.2f %s\r\n", sensorName(), sensorValue(), sensorUnit());
    else          Serial.printf("[L2] SENSOR: %s=- errors=%lu\r\n", sensorName(), (unsigned long)sensorErrors());
  }
}

static void reportApi() {
  static uint32_t lastSeq = 0;
  ApiResult a;
  if (!netApi(a) || a.seq == lastSeq) return;   // нових результатів немає
  lastSeq = a.seq;
  if (a.ok) Serial.printf("[L2] API: OK %s=%.4f %s http=%d t=%lums\r\n", apiName(), a.value, apiUnit(),
                          a.httpCode, (unsigned long)a.durationMs);
  else      Serial.printf("[L2] API: FAIL http=%d err=%s t=%lums\r\n", a.httpCode, a.error,
                          (unsigned long)a.durationMs);
}

// Збирає те, що показує дисплей. Драйвер екрана нічого не знає про мережу й датчик.
static void fillUi(UiData& u) {
  ApiResult a;
  netApi(a);
  MqttStats ms;
  mqttStats(ms);
  u.board = BOARD_SHORT;
  u.netState = netStateName();
  u.online = netOnline();
  u.rssi = netRssi();
  u.ip = netIp();
  u.ssid = WIFI_SSID;
  u.timeOk = netTimeValid();
  netClock(u.clock, sizeof(u.clock));
  u.sensorOk = sensorValid();
  u.sensorValue = sensorValue();
  u.sensorName = sensorName();
  u.sensorUnit = sensorUnit();
  u.apiOk = a.ok;
  u.apiValid = a.valid;
  u.apiValue = a.value;
  u.apiName = apiName();
  u.apiUnit = apiUnit();
  u.apiAgeS = a.valid ? (millis() - a.atMs) / 1000 : 0;
  u.apiError = a.error;
  u.mode = MODE_NAMES[(int)mode];
  u.bright = (int)brightness;
  u.mqttState = mqttStateName(ms.state);
  u.mqttOnline = mqttOnline();
  u.scenario = fsmScenarioName();
  u.fsmState = fsmStateName();
  u.fsmIndex = fsmStateIndex();
  u.fsmLeftS = fsmLeftS();
  u.fsmSafe = fsmSafe();
  u.fsmFrozen = fsmFrozen();
}

void loop() {
  healthFeed();                          // «я живий»: якщо loop() зависне, TWDT перезапустить плату
  // Чекаємо на жест не довше 10 мс: цикл реагує миттєво на події і при цьому віддає процесор іншим задачам.
  Gesture g;
  if (buttonGetGesture(g, pdMS_TO_TICKS(10))) onGesture(g);
  pollSerial();

  uint32_t now = millis();
  ledUpdate(now);
  netUpdate(now);
  sensorUpdate(now);
  reportSensor();
  reportApi();

  // робота №3
  reportMqtt(now);
  handleMqtt();
  fsmUpdate(now);
  LedSignal s;
  if (fsmTakeLed(s)) {                   // автомат змінив стан — його сигнал на світлодіод
    if (s.mode != (uint8_t)Mode::OFF) setBrightness(s.bright, false);   // OFF яскравість не чіпає
    setMode((Mode)s.mode);
  }
  if (fsmTakeChanged()) publishFsm();
  logFsm();                              // робота №5
  publishLed(now, false);
  // робота №4
  haUpdate(now);                         // Discovery — порціями, поки є місце в черзі
  if (haTakeSync()) {                    // Discovery опубліковано, HA встиг підписатися
    syncAll(now);
    synced = true;                       // робота №5: тепер можна пересилати офлайн-буфер
  }
  publishKit(false);
  checkTelemetry();
  healthCheckHeap();
  // робота №5
  handleWeb();                           // команди зі сторінки і REST API
  replayBacklog();                       // офлайн-буфер → <префікс>/backlog
  storeUpdate(now);                      // відкладений запис у NVS
  evlogUpdate(now);                      // пакет подій — у LittleFS
  WidgetIn wi = { mode != Mode::OFF, (uint8_t)(fsmStateIndex() - 1), sensorValid(), sensorValue(),
                  netTimeValid(), uptimeMs() / 1000 };
  widgetUpdate(now, wi);
  updateWeb();                           // знімок стану і живі оновлення сторінок
  reportWeb();
  static uint32_t lastMaintain = 0;
  if (millis() - lastMaintain >= 1000) { lastMaintain = millis(); webMaintain(); }
  if (brokerSwitchAt && millis() - brokerSwitchAt >= 500) {   // відповідь на broker/set уже пішла
    brokerSwitchAt = 0;
    mqttSetBroker(brokerHost, brokerPort);
  }
  if (factoryAt && millis() - factoryAt >= 500) factoryRun();
  if (restartAt && millis() - restartAt >= 500) {   // дати відповіді піти в мережу
    storeFlush();                        // робота №5: відкладене — у NVS до перезапуску
    widgetFlush();
    evlogFlush();                        // і події з пакета — у журнал
    ESP.restart();
  }

  UiData ui;
  fillUi(ui);
  screenUpdate(now, ui);
}
