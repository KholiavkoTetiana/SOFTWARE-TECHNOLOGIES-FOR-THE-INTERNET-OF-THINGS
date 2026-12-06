#include "mqtt.h"
#include "net.h"
#include "variant.h"
#include <WiFi.h>
#include <PubSubClient.h>
#include <esp_task_wdt.h>   // знадобиться в завданні 7

// ---------- Профіль доставки команд ----------
// TODO (Л3, завдання 1): QoS підписки і чиста/постійна сесія — за вашим профілем DELIVERY (табл. 3.21).
// Профіль DELIVERY=2: QoS 1 і чиста сесія.
static const uint8_t SUB_QOS = 1;
static const bool CLEAN_SESSION = true;

static const uint32_t BACKOFF_MIN_MS   = 1000;    // перша пауза після невдалої спроби
static const uint32_t BACKOFF_MAX_MS   = 60000;   // більше не чекаємо
static const uint16_t SOCKET_TIMEOUT_S = 5;       // скільки чекати CONNACK (типово 15 с)
static const uint16_t BUFFER_SIZE      = 1024;    // типові 256 байт замалі для телеметрії і Discovery
// Топіки команд. Робота №4 додає сюди топіки своїх сутностей через mqttAddSubscription().
static const uint8_t MAX_SUBS = 12;
static const char* subscriptions[MAX_SUBS] = { "led/set", "fsm/set", "config/set", "cmd" };
static uint8_t subCount = 4;

struct OutMsg {
  // Робота №4: повідомлення Discovery — до ≈ 650 байтів, а топік (без префікса) —
  // "homeassistant/binary_sensor/<префікс>/<id>/config", до ≈ 75 символів.
  char topic[80];      // без префікса
  char payload[768];
  bool retain;
};

static WiFiClient tcp;
static PubSubClient client(tcp);
static TaskHandle_t task = nullptr;
static QueueHandle_t outQueue = nullptr, inQueue = nullptr, eventQueue = nullptr;
static SemaphoreHandle_t lock = nullptr;   // захищає stats, host, port
static MqttStats stats = {};
static volatile MqttState state = MqttState::OFFLINE;
static char host[48] = MQTT_HOST;
static uint16_t port = MQTT_PORT;
static volatile bool brokerChanged = false;
static char clientId[40];

// Повний топік: <префікс>/<sub>
static void fullTopic(char* out, size_t len, const char* sub) {
  snprintf(out, len, "%s/%s", STUDENT_PREFIX, sub);
}

static void setState(MqttState s) {
  state = s;
  xSemaphoreTake(lock, portMAX_DELAY);
  stats.state = s;
  xSemaphoreGive(lock);
}

static void emit(MqttEventType type, int code, uint32_t retryMs) {
  MqttEvent e = { type, code, retryMs };
  xQueueSend(eventQueue, &e, 0);             // журнал не важливіший за роботу: черга повна — пропускаємо
}

// Виклик із client.loop(), тобто в задачі mqtt. Лише копіюємо повідомлення в чергу:
// обробляє його loop(), якому належать світлодіод, автомат і конфігурація.
static void onMessage(char* topic, uint8_t* payload, unsigned int len) {
  size_t pl = strlen(STUDENT_PREFIX);
  if (strncmp(topic, STUDENT_PREFIX, pl) != 0 || topic[pl] != '/') return;
  MqttMsg m;
  strlcpy(m.topic, topic + pl + 1, sizeof(m.topic));
  size_t n = len < sizeof(m.payload) - 1 ? len : sizeof(m.payload) - 1;
  memcpy(m.payload, payload, n);
  m.payload[n] = '\0';
  bool queued = xQueueSend(inQueue, &m, 0) == pdTRUE;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (queued) stats.rx++; else stats.dropped++;
  xSemaphoreGive(lock);
}

// Одна спроба підключення. Блокує задачу: DNS, TCP (до 3 с), CONNACK (до SOCKET_TIMEOUT_S).
// TODO (Л3, завдання 1): підключення «як слід» (п. 3.1.4–3.1.6 методички):
// LWT, birth message і підписки налаштовані тут, єдиному місці доступу до PubSubClient:
//   * LWT: топік <префікс>/status, повідомлення "offline", QoS 1, retain — і CLEAN_SESSION
//     (перевантаження client.connect(id, user, pass, willTopic, willQos, willRetain, willMessage, clean));
//   * одразу після підключення — «народження»: "online" у той самий топік, retain;
//   * підписки на subscriptions[0 … subCount-1] з QoS SUB_QOS.
// Заглушка нижче підключається без LWT і підписується з QoS 0.
static bool connectOnce(uint32_t& tookMs) {
  xSemaphoreTake(lock, portMAX_DELAY);
  client.setServer(host, port);
  xSemaphoreGive(lock);
  tcp.setConnectionTimeout(SOCKET_TIMEOUT_S * 1000UL);

  uint32_t t0 = millis();
  char willTopic[64];
  fullTopic(willTopic, sizeof(willTopic), "status");
  bool ok = client.connect(clientId, nullptr, nullptr, willTopic, 1, true, "offline", CLEAN_SESSION);
  tookMs = millis() - t0;
  if (!ok) return false;

  for (uint8_t i = 0; i < subCount; i++) {
    char t[96];
    fullTopic(t, sizeof(t), subscriptions[i]);
    client.subscribe(t, SUB_QOS);
  }
  client.publish(willTopic, "online", true);
  return true;
}

static void sendQueued() {
  OutMsg m;
  for (int i = 0; i < 4 && xQueueReceive(outQueue, &m, 0) == pdTRUE; i++) {
    char t[112];
    fullTopic(t, sizeof(t), m.topic);
    bool ok = client.publish(t, m.payload, m.retain);
    xSemaphoreTake(lock, portMAX_DELAY);
    if (ok) stats.tx++; else stats.dropped++;
    xSemaphoreGive(lock);
  }
}

static void mqttTask(void*) {
  // TODO (Л3, завдання 7): підписати цю задачу на сторожовий таймер (esp_task_wdt_add)
  //   і скидати його на кожному проході циклу нижче (esp_task_wdt_reset).
  esp_task_wdt_add(nullptr);
  client.setCallback(onMessage);
  client.setBufferSize(BUFFER_SIZE);
  client.setKeepAlive(MQTT_KEEPALIVE_S);
  client.setSocketTimeout(SOCKET_TIMEOUT_S);

  uint32_t since = millis();
  uint32_t retry = BACKOFF_MIN_MS;
  // TODO (Л3, завдання 2): замість сталої паузи — експоненційна

  for (;;) {
    uint32_t now = millis();
    esp_task_wdt_reset();

    if (brokerChanged) {                                 // команда broker: почати з нуля
      brokerChanged = false;
      if (state == MqttState::ONLINE) client.disconnect();
      retry = BACKOFF_MIN_MS;
      since = now;
      setState(MqttState::OFFLINE);
    }

    // TODO (Л3, завдання 2): автомат з'єднання з брокером (п. 3.1.7 методички):
    //   CONNECTING -> успіх: лічильник connects, пауза знову BACKOFF_MIN_MS, подія CONNECTED -> ONLINE;
    //                 невдача: fails, lastRc = client.state(), пауза retry = backoff,
    //                 наступна backoff = min(2·backoff, BACKOFF_MAX_MS), подія FAILED -> BACKOFF;
    //   ONLINE     -> Wi-Fi зник: закрити сокет БЕЗ DISCONNECT (tcp.stop()), losses++, подія LOST -> OFFLINE;
    //                 client.loop() повернув false: losses++, подія LOST, пауза BACKOFF_MIN_MS -> BACKOFF;
    //   BACKOFF    -> Wi-Fi зник -> OFFLINE; минула пауза retry -> CONNECTING.
    // Заглушка: стала пауза 5 с, обриви не рахуються і не потрапляють у журнал.
    // Автомат з'єднання з брокером із експоненційним backoff:
    //   CONNECTING -> успіх: лічильник connects, пауза знову BACKOFF_MIN_MS, подія CONNECTED -> ONLINE;
    //                 невдача: fails, lastRc = client.state(), пауза retry = backoff,
    //                 наступна backoff = min(2·backoff, BACKOFF_MAX_MS), подія FAILED -> BACKOFF;
    //   ONLINE     -> Wi-Fi зник: закрити сокет БЕЗ DISCONNECT (tcp.stop()), losses++, подія LOST -> OFFLINE;
    //                 client.loop() повернув false: losses++, подія LOST, пауза BACKOFF_MIN_MS -> BACKOFF;
    //   BACKOFF    -> Wi-Fi зник -> OFFLINE; минула пауза retry -> CONNECTING.
    // Заглушка: стала пауза 5 с, обриви не рахуються і не потрапляють у журнал.
    switch (state) {
      case MqttState::OFFLINE:
        if (netOnline()) setState(MqttState::CONNECTING);
        break;

      case MqttState::CONNECTING: {
        emit(MqttEventType::CONNECTING, 0, 0);
        uint32_t took;
        if (connectOnce(took)) {
          xSemaphoreTake(lock, portMAX_DELAY);
          stats.connects++;
          stats.onlineSinceMs = millis();
          stats.backoffMs = BACKOFF_MIN_MS;
          xSemaphoreGive(lock);
          retry = BACKOFF_MIN_MS;
          setState(MqttState::ONLINE);
          emit(MqttEventType::CONNECTED, (int)took, 0);
        } else {
          xSemaphoreTake(lock, portMAX_DELAY);
          stats.fails++;
          stats.lastRc = client.state();
          stats.backoffMs = retry;
          xSemaphoreGive(lock);
          emit(MqttEventType::FAILED, client.state(), retry);
          since = millis();
          setState(MqttState::BACKOFF);
          retry = retry >= BACKOFF_MAX_MS / 2 ? BACKOFF_MAX_MS : retry * 2;
        }
        break;
      }

      case MqttState::ONLINE:
        if (!netOnline()) {
          tcp.stop();
          xSemaphoreTake(lock, portMAX_DELAY);
          stats.losses++;
          stats.lastRc = client.state();
          xSemaphoreGive(lock);
          emit(MqttEventType::LOST, client.state(), 0);
          since = millis();
          setState(MqttState::OFFLINE);
        } else if (!client.loop()) {
          int rc = client.state();
          xSemaphoreTake(lock, portMAX_DELAY);
          stats.losses++;
          stats.lastRc = rc;
          stats.backoffMs = BACKOFF_MIN_MS;
          xSemaphoreGive(lock);
          emit(MqttEventType::LOST, rc, BACKOFF_MIN_MS);
          since = millis();
          retry = BACKOFF_MIN_MS;
          setState(MqttState::BACKOFF);
        } else {
          sendQueued();
        }
        break;

      case MqttState::BACKOFF:
        if (!netOnline()) setState(MqttState::OFFLINE);
        else if (now - since >= retry) setState(MqttState::CONNECTING);
        break;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ---------- Публічний інтерфейс (викликається з loop()) ----------
void mqttBegin() {
  snprintf(clientId, sizeof(clientId), "%s-esp", STUDENT_PREFIX);
  lock = xSemaphoreCreateMutex();
  outQueue = xQueueCreate(8, sizeof(OutMsg));
  inQueue = xQueueCreate(8, sizeof(MqttMsg));
  eventQueue = xQueueCreate(8, sizeof(MqttEvent));
  // Пріоритет 1, як у loop(): connect() чекає CONNACK активним циклом без yield,
  // і з вищим пріоритетом задача забрала б процесор в основного циклу.
  xTaskCreate(mqttTask, "mqtt", 6144, nullptr, 1, &task);
}

bool mqttPublish(const char* sub, const char* payload, bool retain) {
  bool ok = false;
  if (state == MqttState::ONLINE && strlen(payload) < sizeof(OutMsg::payload) &&
      strlen(sub) < sizeof(OutMsg::topic)) {           // обрізаний топік — це чужий топік: не надсилаємо
    OutMsg m;
    strlcpy(m.topic, sub, sizeof(m.topic));
    strlcpy(m.payload, payload, sizeof(m.payload));
    m.retain = retain;
    ok = xQueueSend(outQueue, &m, 0) == pdTRUE;
  }
  if (!ok) {
    xSemaphoreTake(lock, portMAX_DELAY);
    stats.dropped++;
    xSemaphoreGive(lock);
  }
  return ok;
}

bool mqttNextMessage(MqttMsg& m) { return inQueue && xQueueReceive(inQueue, &m, 0) == pdTRUE; }
bool mqttNextEvent(MqttEvent& e) { return eventQueue && xQueueReceive(eventQueue, &e, 0) == pdTRUE; }
bool mqttOnline() { return state == MqttState::ONLINE; }

void mqttStats(MqttStats& s) {
  xSemaphoreTake(lock, portMAX_DELAY);
  s = stats;
  xSemaphoreGive(lock);
}

const char* mqttStateName(MqttState s) {
  switch (s) {
    case MqttState::OFFLINE:    return "OFFLINE";
    case MqttState::CONNECTING: return "CONNECTING";
    case MqttState::ONLINE:     return "ONLINE";
    case MqttState::BACKOFF:    return "BACKOFF";
  }
  return "?";
}

const char* mqttClientId() { return clientId; }
const char* mqttHost() { return host; }
uint16_t mqttPort() { return port; }
uint8_t mqttSubQos() { return SUB_QOS; }
bool mqttCleanSession() { return CLEAN_SESSION; }

void mqttSetBroker(const char* h, uint16_t p) {
  // Робота №5: викликається й до mqttBegin() (брокер з NVS) — тоді м'ютекса ще немає, а задачі mqtt, від якої
  // треба захищатися, теж. Без цієї перевірки xSemaphoreTake(NULL) — assert і перезапуск на кожному старті.
  if (lock) xSemaphoreTake(lock, portMAX_DELAY);
  strlcpy(host, h, sizeof(host));
  port = p;
  if (lock) xSemaphoreGive(lock);
  brokerChanged = true;
}

UBaseType_t mqttStackFree() { return task ? uxTaskGetStackHighWaterMark(task) : 0; }

// ----- Робота №4 -----
bool mqttAddSubscription(const char* sub) {
  if (task || subCount >= MAX_SUBS) return false;   // лише до запуску задачі mqtt
  subscriptions[subCount++] = sub;                   // рядок має жити весь час роботи (літерал)
  return true;
}

UBaseType_t mqttQueueSpace() { return outQueue ? uxQueueSpacesAvailable(outQueue) : 0; }
