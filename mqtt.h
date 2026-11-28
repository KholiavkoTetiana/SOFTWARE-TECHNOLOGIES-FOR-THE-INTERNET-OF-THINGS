#pragma once
#include <Arduino.h>

// MQTT-клієнт в окремій задачі FreeRTOS: автомат з'єднання з брокером, LWT,
// підписки на команди, черга вихідних і черга вхідних повідомлень.
// Бібліотека PubSubClient не потокобезпечна, тому до неї звертається лише задача mqtt.

enum class MqttState : uint8_t { OFFLINE, CONNECTING, ONLINE, BACKOFF };

// Вхідне повідомлення: топік без префікса студента ("led/set", "fsm/set", …).
struct MqttMsg {
  char topic[24];
  char payload[232];
};

// Подія для журналу: друкує її loop(), задача mqtt сама нічого не друкує.
enum class MqttEventType : uint8_t { CONNECTING, CONNECTED, FAILED, LOST };
struct MqttEvent {
  MqttEventType type;
  int code;            // CONNECTED: тривалість, мс; FAILED і LOST: код стану PubSubClient
  uint32_t retryMs;    // FAILED: через скільки нова спроба
};

struct MqttStats {
  MqttState state;
  uint32_t connects, fails, losses;   // успішні підключення, невдалі спроби, обриви
  uint32_t rx, tx, dropped;           // отримано, надіслано, відкинуто (офлайн або черга повна)
  uint32_t backoffMs;                 // пауза перед наступною спробою
  uint32_t onlineSinceMs;
  int lastRc;                         // останній код стану PubSubClient
};

void        mqttBegin();
bool        mqttPublish(const char* sub, const char* payload, bool retain);   // у чергу; false — відкинуто
bool        mqttNextMessage(MqttMsg& m);     // для loop(): наступна команда, не чекає
bool        mqttNextEvent(MqttEvent& e);     // для loop(): наступна подія журналу
bool        mqttOnline();
void        mqttStats(MqttStats& s);
const char* mqttStateName(MqttState s);
const char* mqttClientId();
const char* mqttHost();
uint16_t    mqttPort();
void        mqttSetBroker(const char* host, uint16_t port);   // для експериментів: інший брокер
uint8_t     mqttSubQos();
bool        mqttCleanSession();
UBaseType_t mqttStackFree();

// ----- Додано в роботі №4 -----
bool        mqttAddSubscription(const char* sub);   // ще один топік команд (до mqttBegin())
UBaseType_t mqttQueueSpace();                       // скільки вільних місць у черзі публікації
