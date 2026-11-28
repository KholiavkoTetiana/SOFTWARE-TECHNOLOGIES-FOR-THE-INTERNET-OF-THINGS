// ПТІР · Лабораторна робота №4 — ПЛК під керуванням Home Assistant (шаблон).
// Основа — роботи №1–3: світлодіод із ШІМ, кнопка з жестами, Wi-Fi, час, дані з інтернету, датчик,
// дисплей, MQTT (телеметрія, команди, конфігурація, LWT), автомат станів, сторожовий таймер.
// Додано: MQTT Discovery (ha.cpp), події жестів, сутності набору варіанта, реакція на перезапуск HA.
// Позначки TODO (Л4, …) — завдання цієї роботи; позначки попередніх робіт — у вашому проєкті вже зроблено.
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
#include <ArduinoJson.h>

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
}

static void setBrightness(float b, bool report = true) {
  brightness = constrain(b, 0.0f, 100.0f);
  refreshLed();
  if (report) Serial.printf("[L1] BRIGHT: %.0f\r\n", brightness);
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
  Serial.printf("FSM: ERROR %s\r\n", fsmLastError());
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

// Усе або нічого: спершу перевіряємо всі ключі, і лише тоді застосовуємо.
static bool configApply(const char* json, char* err, size_t errLen) {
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
      Serial.printf("CONFIG: OK %s\r\n", buf);
      publishConfig();
      return true;
    }
  }
  Serial.printf("CONFIG: ERROR %s\r\n", err);
  return false;
}

// ---------- Телеметрія і відомості про пристрій ----------
static uint32_t telemetrySeq = 0;
static uint32_t lastTelemetry = 0;
[[maybe_unused]] static float lastSentSensor = NAN;   // для report = change (EXTRA_PARAM 3)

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
  Serial.printf("TELEMETRY: seq=%lu bytes=%u %s\r\n", (unsigned long)telemetrySeq, (unsigned)n,
                ok ? "OK" : "DROPPED");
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
  d["fw"] = "lab4";
  d["kit"] = HA_KIT;
  d["automation"] = AUTOMATION;
  d["discovery"] = haDiscoveryPrefix();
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
  Serial.println("HA: SYNC");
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
      Serial.printf("SCREEN: %s\r\n", screenEnabled() ? "ON" : "OFF");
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
    restartAt = millis();
    return true;
  }
  // Л4, завдання 4: команда "fetch" (KIT_FETCH) — не в наборі варіанта 20 (HA_KIT 1).
  snprintf(err, errLen, "unknown: ping | telemetry | restart");
  return false;
}

static void handleMqtt() {
  MqttMsg m;
  while (mqttNextMessage(m)) {
    Serial.printf("MQTT: RX %s %s\r\n", m.topic, m.payload);
    if (!strcmp(m.topic, "homeassistant/status")) {   // birth / will самого HA — не команда, без reply
      haStatus(m.payload);
      continue;
    }
    if (!m.payload[0]) continue;          // порожнє повідомлення — хтось видалив retained, це не команда
    char err[64] = "";
    bool ok;
    if (kitTopic(m.topic)) {
      ok = kitCommand(m.topic, m.payload, err, sizeof(err));
    } else if (!strcmp(m.topic, "led/set")) {
      ok = ledCommand(m.payload, err, sizeof(err));
      if (!ok) Serial.printf("[L1] LED: ERROR %s\r\n", err);
    } else if (!strcmp(m.topic, "fsm/set")) {
      ok = fsmText(m.payload, err, sizeof(err));
    } else if (!strcmp(m.topic, "config/set")) {
      ok = configApply(m.payload, err, sizeof(err));
    } else if (!strcmp(m.topic, "cmd")) {
      ok = serviceCommand(m.payload, err, sizeof(err));
    } else {
      ok = false;
      snprintf(err, sizeof(err), "unknown topic");
    }
    reply(m.topic, ok, err);
  }
}

// Події задачі mqtt — у журнал; зміна зв'язку — автомату (політика втрати зв'язку).
static void reportMqtt(uint32_t now) {
  MqttEvent e;
  MqttStats s;
  while (mqttNextEvent(e)) {
    switch (e.type) {
      case MqttEventType::CONNECTING:
        Serial.printf("MQTT: CONNECTING %s:%u id=%s\r\n", mqttHost(), mqttPort(), mqttClientId());
        break;
      case MqttEventType::CONNECTED:
        Serial.printf("MQTT: OK t=%dms qos=%u session=%s\r\n", e.code, mqttSubQos(),
                      mqttCleanSession() ? "clean" : "persistent");
        haAnnounce();                      // робота №4: спершу Discovery, стан — після нього (haTakeSync)
        break;
      case MqttEventType::FAILED:
        Serial.printf("MQTT: FAIL rc=%d retry=%lums\r\n", e.code, (unsigned long)e.retryMs);
        break;
      case MqttEventType::LOST:
        mqttStats(s);
        Serial.printf("MQTT: LOST rc=%d n=%lu\r\n", e.code, (unsigned long)s.losses);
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
                "mqtt=%s fsm=%s scenario=%s mqttStack=%u ha=%s kit=%d\r\n",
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
                (unsigned)mqttStackFree(), haLinkName(hs.ha), HA_KIT);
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
  Serial.printf("MQTT state=%s host=%s:%u id=%s qos=%u session=%s keepalive=%d connects=%lu fails=%lu "
                "losses=%lu rx=%lu tx=%lu dropped=%lu backoff=%lums\r\n",
                mqttStateName(s.state), mqttHost(), mqttPort(), mqttClientId(), mqttSubQos(),
                mqttCleanSession() ? "clean" : "persistent", MQTT_KEEPALIVE_S,
                (unsigned long)s.connects, (unsigned long)s.fails, (unsigned long)s.losses,
                (unsigned long)s.rx, (unsigned long)s.tx, (unsigned long)s.dropped,
                (unsigned long)s.backoffMs);
}

static void printFsm() {
  Serial.printf("FSM scenario=%s state=%s left=%lus safe=%d frozen=%d policy=%d %s=%d commands=\"%s\"\r\n",
                fsmScenarioName(), fsmStateName(), (unsigned long)fsmLeftS(), fsmSafe(), fsmFrozen(),
                LINK_POLICY, fsmParamName(), fsmParam(), fsmCommandList());
}

static void printHa() {
  HaStats h;
  haStats(h);
  Serial.printf("HA prefix=%s ha=%s entities=%u announces=%lu bytes=%lu max=%u t=%lums kit=%d "
                "screen=%d page=%d lock=%d fetch=%d automation=%d\r\n",
                haDiscoveryPrefix(), haLinkName(h.ha), h.entities, (unsigned long)h.announces,
                (unsigned long)h.bytes, h.maxBytes, (unsigned long)h.tookMs, HA_KIT,
                KIT_SCREEN, KIT_PAGE, KIT_LOCK, KIT_FETCH, AUTOMATION);
}

static void printDiag() {
  HeapInfo h;
  healthHeap(h);
  Serial.printf("DIAG uptime=%lus reset=%s heap=%lu heapMin=%lu maxBlock=%lu loopStack=%u btnStack=%u "
                "fetchStack=%u mqttStack=%u wdt=%ds\r\n",
                (unsigned long)(uptimeMs() / 1000), healthResetReason(), (unsigned long)h.freeBytes,
                (unsigned long)h.minFree, (unsigned long)h.maxBlock,
                (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)buttonStackFree(),
                (unsigned)netStackFree(), (unsigned)mqttStackFree(), WDT_TIMEOUT_S);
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
    Serial.println("         ha | ha list | ha announce | ha clear | press <click|double|long>");
    Serial.printf("Автомат %s: %s\r\n", fsmScenarioName(), fsmCommandList());
  } else if (!strcmp(cmd, "status")) {
    printStatus();
  } else if (!strcmp(cmd, "net")) {
    if (arg) {
      netSetLink(!strcasecmp(arg, "on"));
      Serial.printf("NET: LINK %s\r\n", netLinkEnabled() ? "ON" : "OFF");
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
    Serial.printf("SCREEN: %s\r\n", screenEnabled() ? "ON" : "OFF");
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
  } else if (!strcmp(cmd, "broker")) {
    if (!arg) {
      Serial.println("ERROR: broker <host> [port] | broker default");
    } else {
      char host[48] = "";
      char extra[16] = "";
      int fields = sscanf(arg, "%47s %15s", host, extra);
      uint16_t port = MQTT_PORT;
      bool valid = fields >= 1;
      if (!strcmp(host, "default")) {
        if (fields != 1) valid = false;
        strlcpy(host, MQTT_HOST, sizeof(host));
      } else if (fields == 2) {
        char* end = nullptr;
        unsigned long parsed = strtoul(extra, &end, 10);
        valid = *extra && end && *end == '\0' && parsed >= 1 && parsed <= 65535;
        port = (uint16_t)parsed;
      }
      if (!valid || !host[0]) {
        Serial.println("ERROR: broker <host> [port] | port 1..65535");
      } else {
        mqttSetBroker(host, port);
        Serial.printf("BROKER: %s:%u\r\n", host, port);
      }
    }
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
      Serial.printf("CONFIG %s\r\n", buf);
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
  } else if (!strcmp(cmd, "hang")) {
    healthHang();
  } else if (!strcmp(cmd, "restart")) {
    Serial.println("RESTART");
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
  Serial.println("=== ПТІР · Лабораторна робота №4 ===");
  Serial.printf("Студент: %s | префікс: %s | варіант: %d\r\n", STUDENT_NAME, STUDENT_PREFIX, VARIANT_NO);
  if (!strcmp(STUDENT_PREFIX, "prizvyshche0101"))   // дані студента ще не заповнено
    Serial.println("УВАГА: задайте STUDENT_NAME і STUDENT_PREFIX у variant.h");
  Serial.printf("Плата: %s (%s) | чип: %s rev %d | ядро Arduino %d.%d.%d\r\n", BOARD_NAME, BUILD_TARGET,
                ESP.getChipModel(), ESP.getChipRevision(),
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  Serial.printf("Варіант: дисплей %d, датчик %d, джерело %d (період %d с), помилка %d\r\n",
                DISPLAY_TYPE, SENSOR_TYPE, API_SOURCE, API_PERIOD_S, FAIL_POLICY);
  Serial.printf("Варіант: сценарій %d, доставка %d, політика %d, параметр %d, телеметрія %d с\r\n",
                SCENARIO, DELIVERY, LINK_POLICY, EXTRA_PARAM, TELEMETRY_S);
  Serial.printf("Варіант: набір сутностей %d, автоматизація %d, Discovery %s\r\n", HA_KIT, AUTOMATION,
                haDiscoveryPrefix());
  healthBegin();                         // першим: причина скидання і сторожовий таймер

  ledBegin();
  buttonBegin();

  bool screenOk = screenBegin();
  Serial.printf("[L2] DISPLAY: %s %s\r\n", screenPart(), screenOk ? "OK" : "FAIL");
  sensorBegin();
  Serial.printf("[L2] SENSOR: %s %s (%s, %s)\r\n", sensorPart(), "init", sensorName(), sensorUnit());
  netBegin();
  Serial.printf("[L2] API: %s <%s>\r\n", apiName(), apiUrl());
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
  mqttBegin();

  setMode(Mode::OFF);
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
  publishLed(now, false);
  // робота №4
  haUpdate(now);                         // Discovery — порціями, поки є місце в черзі
  if (haTakeSync()) syncAll(now);        // Discovery опубліковано, HA встиг підписатися
  publishKit(false);
  checkTelemetry();
  healthCheckHeap();
  if (restartAt && millis() - restartAt >= 500) ESP.restart();   // дати відповіді піти в мережу

  UiData ui;
  fillUi(ui);
  screenUpdate(now, ui);
}
