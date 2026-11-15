// ПТІР · Лабораторна робота №3 — ПЛК з MQTT, автоматом станів і сторожовим таймером (шаблон).
// Основа — роботи №1–2: світлодіод із ШІМ, кнопка з жестами, Wi-Fi, час, дані з інтернету, датчик і дисплей.
// Додано: MQTT (телеметрія, стан, команди, конфігурація, LWT) у задачі mqtt, автомат станів об'єкта
// (fsm.cpp), сторожовий таймер і контроль пам'яті (health.cpp).
// Позначки TODO (Л3, …) — завдання цієї роботи; позначки попередніх робіт — у вашому проєкті вже зроблено.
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
#include <ArduinoJson.h>

enum class Mode : uint8_t { OFF, ON, BLINK, BREATH };
static const char* MODE_NAMES[] = { "OFF", "ON", "BLINK", "BREATH" };

static Mode mode = Mode::OFF;
static float brightness = 100;   // %
// TODO (Л1, завдання 4): додайте змінні, потрібні вашій схемі жестів (улюблена яскравість, блокування тощо).

// ---------- Патерн режиму BLINK: тривалості [увімк, вимк, увімк, вимк, …], мс ----------
// TODO (Л1, завдання 2): замініть приклад на патерн BLINK_PATTERN з вашого варіанта (таблиця патернів у методичці).
static const uint16_t PATTERN_STEPS[] = { 200, 200, 200, 1000 };   // приклад: рівномірне блимання 1 Гц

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

// ---------- Жести → дії (схема з варіанта) ----------
static void onGesture(Gesture g) {
  if (g != Gesture::HOLD && g != Gesture::LONG_END)
    Serial.printf("[L1] GESTURE: %s\r\n", gestureName(g));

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
  snprintf(err, errLen, "expected ON, OFF or TOGGLE (JSON: TODO)");
  return false;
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
  Serial.printf("FSM: ERROR %s\n", fsmLastError());
  return false;
}

// ---------- Конфігурація (config/set) ----------
static uint32_t telemetryS = TELEMETRY_S;
// TODO (Л3, завдання 5): змінні для додаткового параметра вашого варіанта (EXTRA_PARAM, табл. 3.22).

// Поточна конфігурація — вміст <префікс>/config/state.
// TODO (Л3, завдання 5): додати параметр сценарію (fsmParamName() / fsmParam()) і додатковий параметр.
static void configToJson(JsonDocument& d) {
  d["telemetry_s"] = telemetryS;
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
  } else {
    snprintf(err, errLen, "unknown key %.24s", k);
  }
  return false;
}

// Застосовує один уже перевірений ключ.
static void configSetKey(const char* k, JsonVariantConst v) {
  if (!strcmp(k, "telemetry_s")) telemetryS = v.as<int>();
  // TODO (Л3, завдання 5): решта ключів.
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
      Serial.printf("CONFIG: OK %s\n", buf);
      publishConfig();
      return true;
    }
  }
  Serial.printf("CONFIG: ERROR %s\n", err);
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
  d["uptime"] = millis() / 1000;
  // TODO (Л3, завдання 3): решта полів телеметрії — таблиця 3.29 методички
  //   (student, time, rssi, led, bright, fsm, sensor, api, heap, heapMin, wifiLost, mqttLost
  //   і name, якщо це ваш додатковий параметр). Значень, яких ще немає, — null, а не 0.
  (void)a; (void)h; (void)ms;

  char buf[512];
  size_t n = serializeJson(d, buf, sizeof(buf));
  bool ok = n < sizeof(buf) - 1 && mqttPublish("telemetry", buf, false);
  Serial.printf("TELEMETRY: seq=%lu bytes=%u %s\n", (unsigned long)telemetrySeq, (unsigned)n,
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
}

// Відомості, що не змінюються під час роботи: публікуються один раз після підключення (retained).
static void publishInfo() {
  JsonDocument d;
  d["prefix"] = STUDENT_PREFIX;
  d["fw"] = "lab3";
  // TODO (Л3, завдання 3): решта полів — таблиця 3.30 методички (student, variant, board, target,
  //   scenario, delivery, policy, reset, ip, client).
  char buf[384];
  serializeJson(d, buf, sizeof(buf));
  mqttPublish("info", buf, true);
}

// Після кожного (пере)підключення: повний стан пристрою, щоб підписники не чекали змін.
static void syncAll(uint32_t now) {
  publishInfo();
  publishLed(now, true);
  publishFsm();
  publishConfig();
  publishTelemetry();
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
  snprintf(err, errLen, "unknown: ping | telemetry | restart");
  return false;
}

static void handleMqtt() {
  MqttMsg m;
  while (mqttNextMessage(m)) {
    Serial.printf("MQTT: RX %s %s\n", m.topic, m.payload);
    if (!m.payload[0]) continue;          // порожнє повідомлення — хтось видалив retained, це не команда
    char err[64] = "";
    bool ok;
    if (!strcmp(m.topic, "led/set")) {
      ok = ledCommand(m.payload, err, sizeof(err));
      if (!ok) Serial.printf("LED: ERROR %s\n", err);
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
        Serial.printf("MQTT: CONNECTING %s:%u id=%s\n", mqttHost(), mqttPort(), mqttClientId());
        break;
      case MqttEventType::CONNECTED:
        Serial.printf("MQTT: OK t=%dms qos=%u session=%s\n", e.code, mqttSubQos(),
                      mqttCleanSession() ? "clean" : "persistent");
        syncAll(now);
        break;
      case MqttEventType::FAILED:
        Serial.printf("MQTT: FAIL rc=%d retry=%lums\n", e.code, (unsigned long)e.retryMs);
        break;
      case MqttEventType::LOST:
        mqttStats(s);
        Serial.printf("MQTT: LOST rc=%d n=%lu\n", e.code, (unsigned long)s.losses);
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
  ApiResult a;
  netApi(a);
  char clk[9];
  netClock(clk, sizeof(clk));
  Serial.printf("STATUS board=\"%s\" target=%s mode=%s bright=%.0f scheme=%d pattern=%d "
                "pwm=%dHz/%dbit curve=%d duty=%lu/%lu uptime=%lums heap=%lu btnStack=%u "
                "net=%s ip=%s rssi=%d retries=%lu time=%s display=\"%s\" sensor=\"%s\" "
                "%s=%.2f%s errs=%lu api=\"%s\" value=%.4f%s ok=%lu fail=%lu last=%lums netStack=%u "
                "mqtt=%s fsm=%s scenario=%s mqttStack=%u\n",
                BOARD_NAME, BUILD_TARGET, MODE_NAMES[(int)mode], brightness, GESTURE_SCHEME, BLINK_PATTERN,
                PWM_FREQ_HZ, PWM_RES_BITS, BRIGHT_CURVE, (unsigned long)ledDuty(), (unsigned long)ledMaxDuty(),
                (unsigned long)millis(), (unsigned long)ESP.getFreeHeap(), (unsigned)buttonStackFree(),
                netStateName(), netIp(), netRssi(), (unsigned long)netReconnects(), clk,
                screenPart(), sensorPart(),
                sensorName(), sensorValid() ? sensorValue() : NAN, sensorUnit(), (unsigned long)sensorErrors(),
                apiName(), a.valid ? a.value : NAN, apiUnit(),
                (unsigned long)a.okCount, (unsigned long)a.failCount, (unsigned long)a.durationMs,
                (unsigned)netStackFree(),
                mqttOnline() ? "ONLINE" : "OFFLINE", fsmStateName(), fsmScenarioName(),
                (unsigned)mqttStackFree());
}

static void printNet() {
  Serial.printf("NET state=%s link=%s ssid=%s ip=%s rssi=%d retries=%lu url=%s\n",
                netStateName(), netLinkEnabled() ? "on" : "off", WIFI_SSID, netIp(), netRssi(),
                (unsigned long)netReconnects(), apiUrl());
}

static void printTime() {
  struct tm t;
  char buf[48] = "not synchronized";
  if (netLocalTime(t)) strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z (day %j)", &t);
  Serial.printf("TIME: %s\n", buf);
}

static void printSensor() {
  if (sensorValid()) Serial.printf("SENSOR: %s=%.2f %s\n", sensorName(), sensorValue(), sensorUnit());
  else               Serial.printf("SENSOR: %s=- errors=%lu\n", sensorName(), (unsigned long)sensorErrors());
}

static void printMqtt() {
  MqttStats s;
  mqttStats(s);
  Serial.printf("MQTT state=%s host=%s:%u id=%s qos=%u session=%s keepalive=%d connects=%lu fails=%lu "
                "losses=%lu rx=%lu tx=%lu dropped=%lu backoff=%lums\n",
                mqttStateName(s.state), mqttHost(), mqttPort(), mqttClientId(), mqttSubQos(),
                mqttCleanSession() ? "clean" : "persistent", MQTT_KEEPALIVE_S,
                (unsigned long)s.connects, (unsigned long)s.fails, (unsigned long)s.losses,
                (unsigned long)s.rx, (unsigned long)s.tx, (unsigned long)s.dropped,
                (unsigned long)s.backoffMs);
}

static void printFsm() {
  Serial.printf("FSM scenario=%s state=%s left=%lus safe=%d frozen=%d policy=%d %s=%d commands=\"%s\"\n",
                fsmScenarioName(), fsmStateName(), (unsigned long)fsmLeftS(), fsmSafe(), fsmFrozen(),
                LINK_POLICY, fsmParamName(), fsmParam(), fsmCommandList());
}

static void printDiag() {
  HeapInfo h;
  healthHeap(h);
  Serial.printf("DIAG uptime=%lus reset=%s heap=%lu heapMin=%lu maxBlock=%lu loopStack=%u btnStack=%u "
                "fetchStack=%u mqttStack=%u wdt=%ds\n",
                (unsigned long)(millis() / 1000), healthResetReason(), (unsigned long)h.freeBytes,
                (unsigned long)h.minFree, (unsigned long)h.maxBlock,
                (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)buttonStackFree(),
                (unsigned)netStackFree(), (unsigned)mqttStackFree(), WDT_TIMEOUT_S);
}

static void handleCommand(char* line) {
  // перше слово — команда, решта рядка — аргумент (у config це JSON із пробілами)
  while (*line == ' ') line++;
  char* arg = strchr(line, ' ');
  if (arg) {
    *arg++ = '\0';
    while (*arg == ' ') arg++;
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
    Serial.printf("Автомат %s: %s\n", fsmScenarioName(), fsmCommandList());
  } else if (!strcmp(cmd, "status")) {
    printStatus();
  } else if (!strcmp(cmd, "net")) {
    if (arg) {
      netSetLink(!strcasecmp(arg, "on"));
      Serial.printf("NET: LINK %s\n", netLinkEnabled() ? "ON" : "OFF");
    } else {
      printNet();
    }
  } else if (!strcmp(cmd, "time")) {
    printTime();
  } else if (!strcmp(cmd, "sensor")) {
    printSensor();
  } else if (!strcmp(cmd, "fetch")) {
    netFetchNow();
    Serial.println("API: REQUESTED");
  } else if (!strcmp(cmd, "page") && arg) {
    screenSetPage(!strcasecmp(arg, "auto") ? -1 : (int8_t)atoi(arg));
    if (screenPageSetting() > 0) Serial.printf("PAGE: %d\n", screenPageSetting());
    else                         Serial.println("PAGE: AUTO");
  } else if (!strcmp(cmd, "screen") && arg) {
    screenSetEnabled(!strcasecmp(arg, "on"));
    Serial.printf("SCREEN: %s\n", screenEnabled() ? "ON" : "OFF");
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
  } else if (!strcmp(cmd, "broker") && arg) {
    char host[48];
    strlcpy(host, arg, sizeof(host));
    char* p = strchr(host, ' ');
    uint16_t port = MQTT_PORT;
    if (p) { *p = '\0'; port = (uint16_t)atoi(p + 1); }
    if (!strcmp(host, "default")) strlcpy(host, MQTT_HOST, sizeof(host));
    mqttSetBroker(host, port);
    Serial.printf("BROKER: %s:%u\n", host, port);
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
      Serial.printf("CONFIG %s\n", buf);
    }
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
    if (c == '\r') continue;
    if (c == '\n') { buf[len] = '\0'; handleCommand(buf); len = 0; }
    else if (len < sizeof(buf) - 1) buf[len++] = c;
  }
}

// ---------- setup / loop ----------
void setup() {
  Serial.begin(115200);
  delay(500);   // єдина затримка: даємо USB-Serial піднятися (лише під час старту)
  Serial.println();
  Serial.println("=== ПТІР · Лабораторна робота №3 ===");
  Serial.printf("Студент: %s | префікс: %s | варіант: %d\n", STUDENT_NAME, STUDENT_PREFIX, VARIANT_NO);
  if (!strcmp(STUDENT_PREFIX, "prizvyshche0101"))   // дані студента ще не заповнено
    Serial.println("УВАГА: задайте STUDENT_NAME і STUDENT_PREFIX у variant.h");
  Serial.printf("Плата: %s (%s) | чип: %s rev %d | ядро Arduino %d.%d.%d\n", BOARD_NAME, BUILD_TARGET,
                ESP.getChipModel(), ESP.getChipRevision(),
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  Serial.printf("Варіант: дисплей %d, датчик %d, джерело %d (період %d с), помилка %d\n",
                DISPLAY_TYPE, SENSOR_TYPE, API_SOURCE, API_PERIOD_S, FAIL_POLICY);
  Serial.printf("Варіант: сценарій %d, доставка %d, політика %d, параметр %d, телеметрія %d с\n",
                SCENARIO, DELIVERY, LINK_POLICY, EXTRA_PARAM, TELEMETRY_S);
  healthBegin();                         // першим: причина скидання і сторожовий таймер

  ledBegin();
  buttonBegin();

  bool screenOk = screenBegin();
  Serial.printf("DISPLAY: %s %s\n", screenPart(), screenOk ? "OK" : "FAIL");
  sensorBegin();
  Serial.printf("SENSOR: %s %s (%s, %s)\n", sensorPart(), "init", sensorName(), sensorUnit());
  netBegin();
  Serial.printf("API: %s <%s>\n", apiName(), apiUrl());
  fsmBegin();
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
    if (wasValid) Serial.printf("SENSOR: %s=%.2f %s\n", sensorName(), sensorValue(), sensorUnit());
    else          Serial.printf("SENSOR: %s=- errors=%lu\n", sensorName(), (unsigned long)sensorErrors());
  }
}

static void reportApi() {
  static uint32_t lastSeq = 0;
  ApiResult a;
  if (!netApi(a) || a.seq == lastSeq) return;   // нових результатів немає
  lastSeq = a.seq;
  if (a.ok) Serial.printf("API: OK %s=%.4f %s http=%d t=%lums\n", apiName(), a.value, apiUnit(),
                          a.httpCode, (unsigned long)a.durationMs);
  else      Serial.printf("API: FAIL http=%d err=%s t=%lums\n", a.httpCode, a.error,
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
  checkTelemetry();
  healthCheckHeap();
  if (restartAt && millis() - restartAt >= 500) ESP.restart();   // дати відповіді піти в мережу

  UiData ui;
  fillUi(ui);
  screenUpdate(now, ui);
}
