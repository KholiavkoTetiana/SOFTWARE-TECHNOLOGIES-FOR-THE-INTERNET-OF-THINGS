#include "ha.h"
#include "board.h"
#include "mqtt.h"
#include "fsm.h"
#include "screen.h"
#include <ArduinoJson.h>

// Топіки Discovery — під префіксом студента: <префікс>/homeassistant/…
// Такий самий префікс задано в HA (параметри інтеграції MQTT → Discovery prefix), тож HA
// бачить лише ваші пристрої, а не тисячі чужих з публічного брокера.
static const char* const DISCOVERY = "homeassistant";
static const uint32_t SYNC_DELAY_MS = 1500;   // HA підписується на топік стану через ≈ 0,1–0,2 с після
                                              // конфігурації: телеметрію, надіслану раніше, він пропустить
static const UBaseType_t QUEUE_RESERVE = 3;   // місця в черзі для відповідей і команд під час Discovery

// ---------- Що вимірює датчик (робота №2) і що дає джерело даних ----------
struct Measure {
  const char* label;         // назва сутності в HA
  const char* deviceClass;   // клас пристрою HA (nullptr — немає відповідного)
  const char* unit;          // одиниця — така, яку вимагає клас пристрою
  uint8_t precision;         // скільки знаків після коми показувати
};

// TODO (Л4, завдання 2): назва, клас пристрою й одиниця для свого датчика і свого джерела даних
//   (табл. 4.23 методички). Одиниця має бути саме такою, як вимагає клас: "°C", "%", "lx", "km/h", "µg/m³"…
static const Measure SENSOR = { "Температура", "temperature", "°C", 1 };
static const Measure API = { "Дані з інтернету", nullptr, "", 1 };

// ======================= Опис сутностей =======================
// Кожна функція дописує поля, специфічні для своєї сутності. Спільні поля додає buildConfig().
// "~" — базовий топік: HA замінює ним "~" на початку кожного топіка ("~/led/set" → "<префікс>/led/set").

static void measure(JsonDocument& d, const Measure& m, const char* field) {
  char tpl[40];
  snprintf(tpl, sizeof(tpl), "{{ value_json.%s }}", field);
  d["state_topic"] = "~/telemetry";
  d["value_template"] = tpl;               // null у телеметрії → стан «невідомо»
  if (m.deviceClass) d["device_class"] = m.deviceClass;
  d["unit_of_measurement"] = m.unit;
  d["state_class"] = "measurement";        // HA зберігатиме довгострокову статистику (мін/макс/середнє)
  d["suggested_display_precision"] = m.precision;
}

// Приклад 1. Світлодіод — «JSON-світильник»: формат стану і команд підготовлено в роботі №3.
static void led(JsonDocument& d) {
  d["schema"] = "json";
  d["state_topic"] = "~/led/state";
  d["command_topic"] = "~/led/set";
  d["brightness_scale"] = 100;             // яскравість 0..100, а не 0..255
  d["supported_color_modes"].to<JsonArray>().add("brightness");
  d["effect"] = true;
  JsonArray fx = d["effect_list"].to<JsonArray>();
  fx.add("solid");
  fx.add("blink");
  fx.add("breath");
}

static void sensorValue(JsonDocument& d) { measure(d, SENSOR, "sensor"); }
static void apiValue(JsonDocument& d) { measure(d, API, "api"); }

// Приклад 2. Число з конфігурації: команда — JSON в config/set, стан — поле config/state.
// Фільтр tojson будує правильний JSON (лапки, екранування), а не склеює рядки.
static void configNumber(JsonDocument& d, const char* key, float min, float max, float step, const char* unit) {
  char tpl[64];
  d["command_topic"] = "~/config/set";
  snprintf(tpl, sizeof(tpl), "{{ {'%s': value} | tojson }}", key);
  d["command_template"] = tpl;
  d["state_topic"] = "~/config/state";
  snprintf(tpl, sizeof(tpl), "{{ value_json.%s }}", key);
  d["value_template"] = tpl;
  d["min"] = min;
  d["max"] = max;
  d["step"] = step;
  if (unit) d["unit_of_measurement"] = unit;
  d["mode"] = "box";
  d["entity_category"] = "config";         // у HA — у блоці «Конфігурація» сторінки пристрою
}

static void telemetryPeriod(JsonDocument& d) { configNumber(d, "telemetry_s", 5, 3600, 1, "s"); }

// Приклад 3. Діагностичний сенсор із телеметрії.
static void rssi(JsonDocument& d) {
  d["state_topic"] = "~/telemetry";
  d["value_template"] = "{{ value_json.rssi }}";
  d["device_class"] = "signal_strength";
  d["unit_of_measurement"] = "dBm";
  d["state_class"] = "measurement";
  d["entity_category"] = "diagnostic";
}

// TODO (Л4, завдання 2): решта базових сутностей (табл. 4.22 методички) — за зразком прикладів вище:
//   * fsmState      — sensor, клас enum: options — назви всіх станів (fsmStateCount(), fsmStateNameAt()),
//                     значення — поле state з fsm/state, усі поля fsm/state — атрибутами (json_attributes_topic);
//   * fsmParam      — number: параметр сценарію (fsmParamName(), межі, fsmParamUnit()) через configNumber();
//   * link          — binary_sensor «Зв'язок»: топік status, online/offline, клас connectivity, діагностика;
//                     БЕЗ availability_topic (див. поле availability у таблиці ENTITIES);
//   * uptime        — sensor «Час роботи»: поле uptime телеметрії, клас duration, одиниця "s", діагностика;
//   * resetReason   — sensor «Причина запуску»: поле reset з info, діагностика;
//   * restartButton — button «Перезапуск»: payload_press "restart" у ~/cmd, клас restart, категорія config;
//   * сутність додаткового параметра роботи №3 (EXTRA_PARAM): text name, number api_s або select report
//     + number delta.
// TODO (Л4, завдання 3): gesture — event «Кнопка»: топік ~/button/event, event_types click, double, long.
// TODO (Л4, завдання 4): сутності свого набору (KIT_SCREEN, KIT_PAGE, KIT_LOCK, KIT_FETCH — табл. 4.19).

struct Entity {
  const char* component;   // тип сутності HA
  const char* id;          // частина unique_id і entity_id: <префікс>_<id>
  const char* name;        // назва в HA; HA додасть перед нею назву пристрою
  void (*fill)(JsonDocument& d);
  bool availability;       // стежити за <префікс>/status (false — лише для самого стану зв'язку)
};

static const Entity ENTITIES[] = {
  { "light",  "led",         "Світлодіод",        led,             true },
  { "sensor", "sensor",      SENSOR.label,        sensorValue,     true },
  { "sensor", "api",         API.label,           apiValue,        true },
  { "number", "telemetry_s", "Період телеметрії", telemetryPeriod, true },
  { "sensor", "rssi",        "Сигнал Wi-Fi",      rssi,            true },
  // TODO (Л4, завдання 2–4): рядки для решти сутностей. id — такі, як у табл. 4.22 методички
  //   (fsm, param, gesture, link, uptime, reset, restart, name / api_s / report + delta, screen, page, lock,
  //   fetch + api_at): за ними HA складає entity_id, а автоматизації й панель посилаються саме на них.
};
static const uint8_t N_STATIC = sizeof(ENTITIES) / sizeof(ENTITIES[0]);

// Кнопки команд автомата — зі сценарію (fsm.cpp, BUTTONS). Для політик 2 і 3 — ще й «resume»:
// зняти безпечний режим з панелі оператора (квитування).
#if LINK_POLICY == 2 || LINK_POLICY == 3
static const FsmButton RESUME = { "resume", "resume", "Зняти безпечний режим" };
#endif

static uint8_t buttonCount(const FsmButton*& list) {
  uint8_t n = fsmButtons(list);
#if LINK_POLICY == 2 || LINK_POLICY == 3
  for (uint8_t i = 0; i < n; i++) if (!strcmp(list[i].payload, "resume")) return n;   // пральна машина
  return n + 1;
#else
  return n;
#endif
}

static uint8_t total() {
  const FsmButton* b;
  return N_STATIC + buttonCount(b);
}

// Спільні поля + поля сутності. Повертає довжину JSON (0 — не вмістився в буфер).
static size_t buildConfig(uint8_t i, char* topic, size_t topicLen, char* buf, size_t bufLen, bool empty) {
  JsonDocument d;
  const char* component;
  const char* id;
  char name[48] = "";
  char bid[24];
  bool availability = true;             // TODO (Л4, завдання 2): використати нижче
  if (i < N_STATIC) {
    const Entity& e = ENTITIES[i];
    component = e.component;
    id = e.id;
    availability = e.availability;
    strlcpy(name, e.name ? e.name : "", sizeof(name));
    if (!empty) e.fill(d);
  } else {
    const FsmButton* list;
    uint8_t n = fsmButtons(list), k = i - N_STATIC;
#if LINK_POLICY == 2 || LINK_POLICY == 3
    const FsmButton& b = k < n ? list[k] : RESUME;
#else
    const FsmButton& b = list[k];
    (void)n;
#endif
    component = "button";
    snprintf(bid, sizeof(bid), "cmd_%s", b.id);
    id = bid;
    strlcpy(name, b.label, sizeof(name));
    if (!empty) {
      d["command_topic"] = "~/fsm/set";
      d["payload_press"] = b.payload;
    }
  }
  snprintf(topic, topicLen, "%s/%s/%s/%s/config", DISCOVERY, component, STUDENT_PREFIX, id);
  if (empty) { buf[0] = '\0'; return 0; }  // порожнє retained-повідомлення видаляє сутність

  char uid[48];
  snprintf(uid, sizeof(uid), "%s_%s", STUDENT_PREFIX, id);
  d["~"] = STUDENT_PREFIX;
  d["name"] = name;
  d["unique_id"] = uid;                    // «паспорт» сутності: за ним HA впізнає її після перезапусків
  JsonObject dev = d["device"].to<JsonObject>();
  dev["identifiers"].to<JsonArray>().add(STUDENT_PREFIX);   // усі сутності — одного пристрою
  // TODO (Л4, завдання 2): спільні поля (п. 4.1.5 методички):
  //   * availability_topic "~/status", якщо availability (LWT "offline" робить сутності «недоступними»);
  //   * default_entity_id — "<тип>.<префікс>_<id>", наприклад light.<префікс>_led (без нього HA складе
  //     entity_id з назви пристрою і сутності — транслітом);
  //   * у device — name "ПЛК <префікс>", manufacturer "ПТІР", model — BOARD_NAME " (" BUILD_TARGET ")",
  //     sw_version "lab4";
  //   * origin — {"name": "ptir", "sw_version": "lab4"}.
  (void)availability;                      // приберіть, коли використаєте availability вище
  size_t n = serializeJson(d, buf, bufLen);
  return n < bufLen - 1 ? n : 0;
}

// ======================= Порційна публікація =======================
enum class Phase : uint8_t { IDLE, WAIT, SEND, SETTLE };
static Phase phase = Phase::IDLE;
static bool clearing = false;           // публікуємо порожні повідомлення (ha clear)
static uint8_t next = 0;
static uint32_t at = 0;                 // WAIT: коли почати; SETTLE: коли дозволити стан
static uint32_t startedAt = 0;
static bool syncPending = false;
static HaStats stats = {};

void haAnnounce(uint32_t delayMs) {
  clearing = false;
  next = 0;
  at = millis() + delayMs;
  phase = Phase::WAIT;
}

void haClear() {
  clearing = true;
  next = 0;
  at = millis();
  phase = Phase::WAIT;
}

void haUpdate(uint32_t now) {
  if (phase == Phase::IDLE) return;
  if (!mqttOnline()) { phase = Phase::IDLE; return; }   // обрив: після підключення почнемо спочатку
  now = millis();
  if (phase == Phase::WAIT) {
    if ((int32_t)(now - at) < 0) return;
    phase = Phase::SEND;
    startedAt = now;
    stats.bytes = 0;
    stats.maxBytes = 0;
  }
  if (phase == Phase::SEND) {
    uint8_t n = total();
    char topic[80];
    static char buf[768];                // static: не на стеку loop()
    // Не більше, ніж є місця в черзі задачі mqtt: інакше mqttPublish() відкине решту.
    while (next < n && mqttQueueSpace() > QUEUE_RESERVE) {
      size_t len = buildConfig(next, topic, sizeof(topic), buf, sizeof(buf), clearing);
      if (!clearing && len == 0) {
        Serial.printf("HA: ERROR %s too big\n", topic);
      } else if (mqttPublish(topic, buf, true)) {
        stats.bytes += len;
        if (len > stats.maxBytes) stats.maxBytes = len;
      }
      next++;
    }
    if (next < n) return;                // чекаємо, поки задача mqtt звільнить чергу
    stats.tookMs = millis() - startedAt;
    if (clearing) {
      Serial.printf("HA: CLEAR n=%u\n", n);
      phase = Phase::IDLE;
      return;
    }
    stats.announces++;
    Serial.printf("HA: DISCOVERY n=%u bytes=%lu max=%u t=%lums\n", n, (unsigned long)stats.bytes,
                  stats.maxBytes, (unsigned long)stats.tookMs);
    phase = Phase::SETTLE;
    at = now + SYNC_DELAY_MS;
  }
  if (phase == Phase::SETTLE && (int32_t)(now - at) >= 0) {
    phase = Phase::IDLE;
    syncPending = true;
  }
}

bool haTakeSync() {
  bool s = syncPending;
  syncPending = false;
  return s;
}

// Home Assistant після (пере)запуску публікує "online" у свій birth-топік, під час зупинки — "offline".
void haStatus(const char* payload) {
  if (!strcmp(payload, "online")) {
    stats.ha = HaLink::ONLINE;
    Serial.println("HA: ONLINE");
    // TODO (Л4, завдання 5): після перезапуску HA сенсори з телеметрії показують «невідомо», доки
    //   пристрій не надішле телеметрію знову (до TELEMETRY_S секунд). Повторіть Discovery і стан:
    //   haAnnounce() з випадковою паузою 0,5…2,5 с (esp_random()) — щоб пристрої не відповідали разом.
  } else if (!strcmp(payload, "offline")) {
    stats.ha = HaLink::OFFLINE;
    Serial.println("HA: OFFLINE");
  }
}

void haStats(HaStats& s) {
  s = stats;
  s.entities = total();
}

const char* haLinkName(HaLink l) {
  switch (l) {
    case HaLink::ONLINE:  return "online";
    case HaLink::OFFLINE: return "offline";
    default:              return "unknown";
  }
}

void haList() {
  char topic[80];
  static char buf[768];
  uint8_t n = total();
  for (uint8_t i = 0; i < n; i++) {
    size_t len = buildConfig(i, topic, sizeof(topic), buf, sizeof(buf), false);
    JsonDocument d;
    deserializeJson(d, buf);
    Serial.printf("HA %s %u %s \"%s\"\n", d["default_entity_id"] | "-", (unsigned)len, topic,
                  d["name"] | "");
  }
}

const char* haDiscoveryPrefix() {
  static char p[48];
  snprintf(p, sizeof(p), "%s/%s", STUDENT_PREFIX, DISCOVERY);
  return p;
}
