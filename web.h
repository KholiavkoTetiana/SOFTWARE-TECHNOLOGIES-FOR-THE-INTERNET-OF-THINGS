#pragma once
#include <Arduino.h>

class AsyncWebServerRequest;

// Вбудований веб-сервер (бібліотека ESP Async WebServer): сторінка, REST API, живі оновлення
// (LIVE_MODE: WebSocket або SSE), базова автентифікація HTTP.
//
// Обробники запитів виконуються в задачі async_tcp, а не в loop(). Тому вони нічого не змінюють самі:
//   * команда (POST, повідомлення WebSocket) стає в чергу, її виконує loop() — тим самим кодом,
//     що й команди MQTT, — а відповідь HTTP надсилається вже після виконання (request->pause());
//   * стан сторінка бере зі знімка JSON, який оновлює loop() (так само дисплей отримує UiData).

struct WebCmd {
  uint32_t id = 0;
  char     topic[24] = "";     // той самий топік, що в MQTT: "led/set", "fsm/set", "config/set", …
  char     payload[232] = "";
  bool     viaSocket = false;  // прийшла повідомленням WebSocket (інакше — запитом REST)
};

struct WebStats {
  uint32_t requests;       // HTTP-запитів
  uint32_t commands;       // команд передано в loop()
  uint32_t authFails;      // спроб входу з неправильним паролем
  uint32_t rejected;       // відхилено до черги: не JSON, завеликий запит, черга повна
  uint32_t pushes;         // живих оновлень надіслано
  uint8_t  clients;        // зараз підключено живих клієнтів
  char     lastFailIp[16]; // звідки остання невдала спроба входу
};

void        webBegin();                                  // маршрути і запуск (з setup(), до Wi-Fi можна)
bool        webNextCommand(WebCmd& c);                   // для loop(): наступна команда, не чекає
void        webReply(const WebCmd& c, bool ok, const char* err);   // результат виконання — клієнтові
void        webReplyJson(const WebCmd& c, int code, const char* json);   // відповідь з даними (резервна копія)
void        webSetInfo(const char* json);                // незмінні відомості: GET /api/info
void        webSetState(const char* json);               // знімок стану: GET /api/state
void        webSetConfig(const char* json);              // конфігурація і брокер: GET /api/config
void        webPush(const char* type, const char* json, uint32_t id = 0);   // живе оновлення всім
void        webMaintain();                               // з loop() раз на секунду: прибрати закриті з'єднання
void        webStats(WebStats& s);
const char* webLiveName();                               // "ws" | "sse"

// Для віджета сторінки (widget.cpp): POST url з JSON → команда topic для loop().
// field == nullptr — тіло запиту передається як є; інакше — значення поля field ({"cmd":"call"} → "call").
void        webCommandRoute(const char* url, const char* topic, const char* field);
// Поставити в чергу команду для запиту, який обробник уже прийняв (тіло — r->_tempObject або порожнє).
void        webQueueCommand(AsyncWebServerRequest* r, const char* topic);
