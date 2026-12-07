#include "web.h"
#include "variant.h"
#include "evlog.h"
#include "ha.h"
#include "widget.h"
#include "web_page.h"
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <deque>
#include <mutex>

// Налаштування бібліотек для нашої задачі (стек async_tcp, черги клієнтів) — у build_opt.h.
static AsyncWebServer server(80);
#if LIVE_MODE == 1
static AsyncWebSocket live("/ws");           // двобічний канал: стан до сторінки, команди від неї
#elif LIVE_MODE == 2
static AsyncEventSource live("/events");     // однобічний канал: сервер → сторінка; команди — через REST
#else
  #error "LIVE_MODE має бути 1 (WebSocket) або 2 (SSE)"
#endif

static const size_t BODY_MAX = 512;          // більше тіло команди — 413
static const size_t QUEUE_MAX = 8;           // більше команд у черзі — 503
static const char* const REALM = "PTIR " STUDENT_PREFIX;

// Команда в черзі разом з тим, кому відповісти.
struct Pending {
  WebCmd cmd;
  AsyncWebServerRequestPtr req;              // REST: призупинений запит (слабкий вказівник)
  uint32_t client = 0;                       // WebSocket: номер клієнта
  uint32_t msgId = 0;                        // WebSocket: номер повідомлення клієнта
};

static std::mutex mtx;                       // черга, знімки, статистика: їх ділять async_tcp і loop()
static std::deque<Pending> queue;
static Pending current;                      // команда, яку зараз виконує loop() (лише loop())
static uint32_t nextId = 1;
static WebStats st = {};
static String snapInfo = "{}", snapState = "{}", snapConfig = "{}";

// ---------- Відповіді ----------
static void sendJson(AsyncWebServerRequest* r, int code, const char* json) {
  AsyncWebServerResponse* resp = r->beginResponse(code, "application/json", json);
  resp->addHeader("Cache-Control", "no-store");   // стан змінюється: браузер не має його кешувати
  r->send(resp);
}

static void sendError(AsyncWebServerRequest* r, int code, const char* err) {
  JsonDocument d;
  d["ok"] = false;
  d["error"] = err;
  char b[160];
  serializeJson(d, b, sizeof(b));
  sendJson(r, code, b);
}

static void sendSnapshot(AsyncWebServerRequest* r, const String& snap) {
  AsyncWebServerResponse* resp;
  {
    std::lock_guard<std::mutex> g(mtx);      // копія під м'ютексом: loop() може якраз оновлювати знімок
    resp = r->beginResponse(200, "application/json", snap.c_str());
  }
  resp->addHeader("Cache-Control", "no-store");
  r->send(resp);
}

// ---------- Черга команд ----------
static bool enqueue(Pending& p) {
  std::lock_guard<std::mutex> g(mtx);
  if (queue.size() >= QUEUE_MAX) { st.rejected++; return false; }
  p.cmd.id = nextId++;
  queue.push_back(std::move(p));
  st.commands++;
  return true;
}

// Тіло POST приходить частинами до виклику обробника: збираємо в буфер запиту.
// _tempObject бібліотека звільняє сама (free()), тому — calloc(), а не new.
static void collectBody(AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t total) {
  if (total > BODY_MAX) return;              // обробник відповість 413
  if (index == 0) r->_tempObject = calloc(total + 1, 1);
  if (r->_tempObject) memcpy((uint8_t*)r->_tempObject + index, data, len);
}

// REST-команда: перевірити формат запиту, поставити в чергу і призупинити запит до відповіді loop().
static void handleCommand(AsyncWebServerRequest* r, const char* topic, const char* field) {
  if (r->contentLength() > BODY_MAX) return sendError(r, 413, "body too large");
  // Лише JSON: звичайна HTML-форма з чужого сайту не може надіслати такий запит без дозволу CORS (п. 5.1.8)
  if (!r->contentType().startsWith("application/json")) return sendError(r, 415, "Content-Type must be application/json");
  const char* body = (const char*)r->_tempObject;
  Pending p;
  strlcpy(p.cmd.topic, topic, sizeof(p.cmd.topic));
  if (!field) {
    if (!body || !*body) return sendError(r, 400, "empty body");
    strlcpy(p.cmd.payload, body, sizeof(p.cmd.payload));
  } else {
    JsonDocument d;
    if (!body || deserializeJson(d, body) || !d[field].is<const char*>()) {
      char e[48];
      snprintf(e, sizeof(e), "expected {\"%s\": \"...\"}", field);
      return sendError(r, 400, e);
    }
    strlcpy(p.cmd.payload, d[field].as<const char*>(), sizeof(p.cmd.payload));
  }
  p.cmd.viaSocket = false;
  p.req = r->pause();                        // відповідь надішле loop() після виконання — webReply()
  if (!enqueue(p)) sendError(r, 503, "busy: too many commands");
}

void webQueueCommand(AsyncWebServerRequest* r, const char* topic) {
  Pending p;
  strlcpy(p.cmd.topic, topic, sizeof(p.cmd.topic));
  if (r->_tempObject) strlcpy(p.cmd.payload, (const char*)r->_tempObject, sizeof(p.cmd.payload));
  p.req = r->pause();
  if (!enqueue(p)) sendError(r, 503, "busy: too many commands");
}

void webCommandRoute(const char* url, const char* topic, const char* field) {
  server.on(url, HTTP_POST, [topic, field](AsyncWebServerRequest* r) { handleCommand(r, topic, field); },
            nullptr, collectBody);
}

bool webNextCommand(WebCmd& c) {
  std::lock_guard<std::mutex> g(mtx);
  if (queue.empty()) return false;
  current = std::move(queue.front());
  queue.pop_front();
  c = current.cmd;
  return true;
}

void webReply(const WebCmd& c, bool ok, const char* err) {
  if (c.id != current.cmd.id) return;
  JsonDocument d;
  if (c.viaSocket) {
    d["type"] = "reply";
    d["id"] = current.msgId;
  }
  d["to"] = c.topic;
  d["ok"] = ok;
  if (!ok) d["error"] = err;
  char b[200];
  serializeJson(d, b, sizeof(b));
#if LIVE_MODE == 1
  if (c.viaSocket) {
    live.text(current.client, b);
    current = Pending();
    return;
  }
#endif
  if (auto r = current.req.lock()) {         // клієнт міг уже піти — тоді відповідати нікому
    AsyncWebServerResponse* resp = r->beginResponse(ok ? 200 : 400, "application/json", b);
    resp->addHeader("Cache-Control", "no-store");
    r->send(resp);
  }
  current = Pending();
}

void webReplyJson(const WebCmd& c, int code, const char* json) {
  if (c.id != current.cmd.id) return;
  if (auto r = current.req.lock()) {
    AsyncWebServerResponse* resp = r->beginResponse(code, "application/json", json);
    resp->addHeader("Cache-Control", "no-store");
    r->send(resp);
  }
  current = Pending();
}

// ---------- Журнал: GET /api/log?n=50&after=<номер> (n ≤ 100) ----------
static void recToJson(const LogRec& r, JsonDocument& d) {
  char time[20];
  evlogTime(r, time, sizeof(time));
  d["n"] = r.n;
  d["time"] = time;
  d["boot"] = r.boot;
  d["up"] = r.up;
  d["src"] = r.src;
  d["msg"] = r.msg;
}

// AsyncResponseStream збирає відповідь у RAM цілком, тому буфер — одразу на всю відповідь. Інакше, коли місця
// бракує, буфер збільшується рівно на нестачу з копіюванням уже записаного — і так на кожному записі: у Wokwi
// 200 подій не вклалися в 10 с. ≈ 110 байтів на подію, з запасом — 128; не вистачить — буфер доросте сам.
// n — не більше 100: 13 КБ одним шматком купи поруч із TLS (≈ 50 КБ) — уже відчутно.
static const uint16_t LOG_MAX = 100;
static const size_t LOG_JSON_MAX = 128;

static void handleLog(AsyncWebServerRequest* r) {
  long n = r->hasParam("n") ? r->getParam("n")->value().toInt() : 50;
  long after = r->hasParam("after") ? r->getParam("after")->value().toInt() : 0;
  uint16_t count = (uint16_t)constrain(n, 1L, (long)LOG_MAX);
  AsyncResponseStream* s = r->beginResponseStream("application/json", count * LOG_JSON_MAX + 2);
  s->addHeader("Cache-Control", "no-store");
  struct Ctx { AsyncResponseStream* out; bool first; } ctx = { s, true };
  s->print('[');
  evlogTail(count, (uint32_t)max(after, 0L), [](const LogRec& rec, void* p) {
    Ctx* c = (Ctx*)p;
    JsonDocument d;
    recToJson(rec, d);
    if (!c->first) c->out->print(',');
    c->first = false;
    serializeJson(d, *c->out);
  }, &ctx);
  s->print(']');
  r->send(s);
}

// Нова подія журналу — одразу на сторінку (викликається з loop(), з evlogAdd()).
static void onLogAdded(const LogRec& r) {
  JsonDocument d;
  recToJson(r, d);
  char b[220];
  serializeJson(d, b, sizeof(b));
  webPush("log", b, r.n);                    // для SSE номер події = id: браузер поверне його в Last-Event-ID
}

// ---------- Живий канал (завдання 5) ----------
#if LIVE_MODE == 1
// TODO (Л5, завдання 5, WebSocket): прийом команд від сторінки (п. 5.1.7 методички).
//   Повідомлення — один текстовий кадр до BODY_MAX байтів: {"id":5,"topic":"led/set","payload":"ON"}
//   (payload — рядок або об'єкт; об'єкт перетворіть назад на рядок JSON: serializeJson(pl, p.cmd.payload, …)).
//   Заповніть Pending (client = c->id(), msgId = id, cmd.viaSocket = true) і поставте в чергу: enqueue(p).
//   Помилки формату і повна черга — одразу відповідь клієнту: {"type":"reply","id":…,"ok":false,"error":"…"}.
static void onSocket(AsyncWebSocket*, AsyncWebSocketClient* c, AwsEventType type, void* arg, uint8_t* data,
                     size_t len) {
  if (type == WS_EVT_CONNECT) {
    c->text("{\"type\":\"hello\"}");
    return;
  }
  (void)arg; (void)data; (void)len;
}
#else
// TODO (Л5, завдання 5, SSE): під час підключення (п. 5.1.7 методички):
//   1) подія "hello" з полем retry 3000 — через скільки мс браузер сам перепідключиться: c->send("{}", "hello", 0, 3000);
//   2) якщо c->lastId() > 0 — браузер перепідключився і повідомив номер останньої отриманої події журналу:
//      дошліть пропущені (не більше 20) — evlogTail(20, c->lastId(), …) і c->send(json, "log", r.n).
static const uint16_t SSE_RESEND_MAX = 20;   // стільки пропущених подій журналу досилаємо після обриву

static void onEventsConnect(AsyncEventSourceClient* c) {
  // retry: 3000 — браузер сам перепідключиться через 3 с після обриву (зробить новий GET /events)
  c->send("{}", "hello", 0, 3000);
  uint32_t last = c->lastId();               // заголовок Last-Event-ID: номер останньої отриманої події журналу
  if (last > 0) {
    // Виконується в задачі async_tcp; evlogTail() потокобезпечний (файли журналу — під м'ютексом evlog).
    evlogTail(SSE_RESEND_MAX, last, [](const LogRec& rec, void* p) {
      JsonDocument d;
      recToJson(rec, d);
      char b[220];
      serializeJson(d, b, sizeof(b));
      ((AsyncEventSourceClient*)p)->send(b, "log", rec.n);
    }, c);
  }
}
#endif

void webPush(const char* type, const char* json, uint32_t id) {
  if (!live.count()) return;
  // TODO (Л5, завдання 5): живе оновлення всім клієнтам (п. 5.1.7 методички):
  //   WebSocket — одне текстове повідомлення {"type":"<type>","data":<json>}: live.textAll(…);
  //   SSE — подія type з даними json і номером id (0 — без номера): live.send(json, type, id).
#if LIVE_MODE == 1
  (void)id;
  String msg;
  msg.reserve(strlen(json) + strlen(type) + 20);
  msg += "{\"type\":\"";
  msg += type;
  msg += "\",\"data\":";
  msg += json;
  msg += '}';
  live.textAll(msg);
#else
  live.send(json, type, id);                 // id ≠ 0 лише для подій журналу: його браузер поверне в Last-Event-ID
#endif
  std::lock_guard<std::mutex> g(mtx);
  st.pushes++;
}

void webMaintain() {
#if LIVE_MODE == 1
  live.cleanupClients();                     // звільнити пам'ять закритих з'єднань WebSocket
#endif
}

// ---------- Автентифікація і облік запитів (завдання 4) ----------
// Проміжний обробник (middleware) виконується перед кожним обробником, зокрема перед рукостисканням
// WebSocket і підпискою SSE.
static AsyncMiddlewareFunction auth([](AsyncWebServerRequest* r, ArMiddlewareNext next) {
  {
    std::lock_guard<std::mutex> g(mtx);
    st.requests++;
  }
  // TODO (Л5, завдання 4): базова автентифікація HTTP (п. 5.1.8 методички):
  //   якщо !r->authenticate(WEB_USER, WEB_PASS) — відповідь 401 із заголовком WWW-Authenticate:
  //   return r->requestAuthentication(AsyncAuthType::AUTH_BASIC, REALM);
  //   а якщо заголовок Authorization у запиті БУВ (r->hasHeader("Authorization")), це невдала спроба входу:
  //   під м'ютексом st.authFails++ і st.lastFailIp = r->client()->remoteIP().toString().
  if (!r->authenticate(WEB_USER, WEB_PASS)) {
    if (r->hasHeader("Authorization")) {     // пароль надіслали, але не той — це спроба входу, а не перший запит
      std::lock_guard<std::mutex> g(mtx);
      st.authFails++;
      strlcpy(st.lastFailIp, r->client()->remoteIP().toString().c_str(), sizeof(st.lastFailIp));
    }
    return r->requestAuthentication(AsyncAuthType::AUTH_BASIC, REALM);   // 401 + WWW-Authenticate
  }
  next();
});

// ---------- Запуск ----------
void webBegin() {
  server.addMiddleware(&auth);

  server.on("/", HTTP_GET, [](AsyncWebServerRequest* r) {
    AsyncWebServerResponse* resp = r->beginResponse(200, "text/html; charset=utf-8", (const uint8_t*)WEB_PAGE,
                                                    strlen(WEB_PAGE));
    resp->addHeader("Cache-Control", "no-cache");   // після перепрошивки — нова сторінка
    r->send(resp);
  });
  server.on("/api/info", HTTP_GET, [](AsyncWebServerRequest* r) { sendSnapshot(r, snapInfo); });
  server.on("/api/state", HTTP_GET, [](AsyncWebServerRequest* r) { sendSnapshot(r, snapState); });
  server.on("/api/config", HTTP_GET, [](AsyncWebServerRequest* r) { sendSnapshot(r, snapConfig); });
  server.on("/api/log", HTTP_GET, handleLog);
  server.on("/api/log", HTTP_DELETE, [](AsyncWebServerRequest* r) { webQueueCommand(r, "log/clear"); });

  // Команди: той самий топік і вміст, що й у MQTT, — виконує їх той самий код у loop()
  webCommandRoute("/api/led", "led/set", nullptr);        // {"state":"ON","brightness":40,"effect":"blink"}
  // TODO (Л5, завдання 4): решта команд (табл. 5.9 методички):
  //   /api/fsm → fsm/set, поле cmd ({"cmd":"call"});      /api/config → config/set, тіло як є;
  //   /api/broker → broker/set, тіло як є;                 /api/cmd → cmd, поле cmd ({"cmd":"restart"});
  //   для свого набору роботи №4: /api/screen → screen/set, поле state; /api/page → page/set, поле page;
  //   /api/lock → lock/set, поле state.
  webCommandRoute("/api/fsm", "fsm/set", "cmd");          // {"cmd":"start"}
  webCommandRoute("/api/config", "config/set", nullptr);  // {"wash_s":30}
  webCommandRoute("/api/broker", "broker/set", nullptr);  // {"host":"broker.emqx.io","port":1883}
  webCommandRoute("/api/cmd", "cmd", "cmd");              // {"cmd":"restart"}
#if KIT_SCREEN
  webCommandRoute("/api/screen", "screen/set", "state");  // {"state":"OFF"}
#endif
#if KIT_PAGE
  webCommandRoute("/api/page", "page/set", "page");       // {"page":"auto"}
#endif
#if KIT_LOCK
  webCommandRoute("/api/lock", "lock/set", "state");
#endif
  widgetRoutes(server);                                   // ендпоїнти віджета варіанта (табл. 5.19)

#if LIVE_MODE == 1
  live.onEvent(onSocket);
#else
  live.onConnect(onEventsConnect);
#endif
  server.addHandler(&live);
  server.onNotFound([](AsyncWebServerRequest* r) { sendError(r, 404, "not found"); });
  evlogOnAdd(onLogAdded);
  server.begin();
  Serial.printf("WEB: STARTED port=80 live=%s auth=basic user=%s\n", webLiveName(), WEB_USER);
}

// ---------- Знімки і статистика ----------
void webSetInfo(const char* json)   { std::lock_guard<std::mutex> g(mtx); snapInfo = json; }
void webSetState(const char* json)  { std::lock_guard<std::mutex> g(mtx); snapState = json; }
void webSetConfig(const char* json) { std::lock_guard<std::mutex> g(mtx); snapConfig = json; }

void webStats(WebStats& s) {
  std::lock_guard<std::mutex> g(mtx);
  s = st;
  s.clients = (uint8_t)live.count();
}

const char* webLiveName() { return LIVE_MODE == 1 ? "ws" : "sse"; }
