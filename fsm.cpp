#include "fsm.h"
#include "variant.h"

static uint8_t cur = 0, prev = 0;
static uint8_t pausedPhase = 0;
static uint32_t elapsedMs = 0, pausedElapsedMs = 0, lastTick = 0;
static const char* cause = "boot";
static bool changed = true, ledPending = true;
static bool linkUp = false, everUp = false, frozen = false;
static uint32_t downSince = 0;
static char lastError[64] = "";

enum : uint8_t { IDLE, FILL, WASH, RINSE, SPIN, DONE, PAUSED, N_STATES };
static const char* const NAMES[N_STATES] =
  { "IDLE", "FILL", "WASH", "RINSE", "SPIN", "DONE", "PAUSED" };
// TODO (Л3, завдання 4): замініть приклад нижче автоматом свого сценарію (табл. 3.20 і п. 3.5.1 методички):
//   стани і їхні назви, сигнал світлодіода в кожному стані, тривалості (timeoutMs),
//   переходи за часом (onTimeout) і за командами (onCommand), відмови з поясненням (reject),
//   безпечний стан (onSafe / onResume), модель (onTick), додаткові поля JSON (extraJson),
//   параметр сценарію для config/set (PARAM_NAME, межі, значення за замовчуванням).
static const LedSignal SIGNALS[N_STATES] =
  { {0, 0}, {1, 60}, {1, 100}, {2, 80}, {2, 100}, {1, 30}, {0, 0} };
static const char* SC_NAME = "washing_machine";
static const char* SC_COMMANDS = "start | pause | resume | stop";
static const char* PARAM_NAME = "wash_s";
static const int PARAM_MIN = 10, PARAM_MAX = 300;
static int param = 30;
static LedSignal ledReq = SIGNALS[IDLE];

// Опис для Home Assistant (робота №4): назва об'єкта, параметр і кнопки команд.
// Л4, завдання 2 (варіант 20, сценарій 3 — пральна машина): назва об'єкта, параметр wash_s (секунди)
//   і кнопка на кожну команду з таблиці сценарію: start, pause, resume, stop.
static const char* OBJ_LABEL = "Пральна машина";
static const char* PARAM_LABEL = "Тривалість прання";
static const char* PARAM_UNIT = "s";
static const FsmButton BUTTONS[] = {       // { id для entity_id, що надіслати в fsm/set, назва кнопки }
  { "start",  "start",  "Старт" },
  { "pause",  "pause",  "Пауза" },
  { "resume", "resume", "Продовжити" },
  { "stop",   "stop",   "Стоп" } };

static uint32_t timeoutMs(uint8_t s) {
  switch (s) {
    case FILL: return 5000;
    case WASH: return (uint32_t)param * 1000UL;
    case RINSE: return 10000;
    case SPIN: return 10000;
    case DONE: return 5000;
    default: return 0;
  }
}

static void go(uint8_t to, const char* why) {
  prev = cur;
  cur = to;
  elapsedMs = 0;
  cause = why;
  changed = ledPending = true;
  ledReq = SIGNALS[to];
  Serial.printf("[L3] FSM: %s -> %s (%s)\r\n", NAMES[prev], NAMES[cur], why);
}

static bool reject(const char* text) {
  strlcpy(lastError, text, sizeof(lastError));
  Serial.printf("[L3] FSM: ERROR %s\r\n", lastError);
  return false;
}

static void onTimeout() {
  switch (cur) {
    case FILL: go(WASH, "timeout"); break;
    case WASH: go(RINSE, "timeout"); break;
    case RINSE: go(SPIN, "timeout"); break;
    case SPIN: go(DONE, "timeout"); break;
    case DONE: go(IDLE, "timeout"); break;
    default: break;
  }
}

static bool onCommand(const char* cmd) {
  if (!strcmp(cmd, "start")) {
    if (cur != IDLE) return reject("start: machine is not IDLE");
    go(FILL, "start");
  } else if (!strcmp(cmd, "pause")) {
    if (cur == IDLE || cur == DONE || cur == PAUSED) return reject("pause: invalid state");
    pausedPhase = cur;
    pausedElapsedMs = elapsedMs;
    go(PAUSED, "pause");
  } else if (!strcmp(cmd, "resume")) {
    if (cur != PAUSED) return reject("resume: machine is not PAUSED");
    uint8_t phase = pausedPhase;
    go(phase, "resume");
    elapsedMs = pausedElapsedMs;
    changed = ledPending = true;
  } else if (!strcmp(cmd, "stop")) {
    if (cur == IDLE) return reject("stop: already IDLE");
    go(IDLE, "stop");
  } else {
    return reject("unknown command");
  }
  return true;
}

void fsmBegin() {
  cur = prev = IDLE;
  elapsedMs = pausedElapsedMs = 0;
  lastTick = millis();
  changed = ledPending = true;
  ledReq = SIGNALS[IDLE];
  Serial.printf("[L3] FSM: scenario=%s state=%s policy=%d\r\n", SC_NAME, NAMES[cur], LINK_POLICY);
}

void fsmUpdate(uint32_t now) {
  uint32_t dt = now - lastTick;
  lastTick = now;
  // TODO (Л3, завдання 6): політика 3 — безпечний стан, якщо зв'язку немає довше GRACE_S.
  if (frozen) return;
  elapsedMs += dt;
  uint32_t limit = timeoutMs(cur);
  if (limit && elapsedMs >= limit) onTimeout();
}

bool fsmCommand(const char* cmd, const char*) {
  lastError[0] = '\0';
  if (!cmd || !*cmd) return reject("empty command");
  return onCommand(cmd);
}

// TODO (Л3, завдання 6): політика LINK_POLICY (табл. 3.13, п. 3.1.10 методички):
//   1 — лише журнал;
//   2 — одразу applySafe(); назад — тільки командою оператора resume (fsmCommand це вже вміє);
//   3 — graceArmed: applySafe(), якщо зв'язку немає GRACE_S (перевірка — у fsmUpdate());
//       коли зв'язок повернувся — скасувати відлік і, якщо безпечний режим діє, applyResume();
//   4 — frozen = true на час обриву (таймери і модель стоять), "[L3] POLICY: FREEZE" / "[L3] POLICY: RUN".
void fsmLink(bool up, uint32_t now) {
  if (up == linkUp) return;
  linkUp = up;
  if (up) {
    if (!everUp) { everUp = true; return; }
    Serial.printf("[L3] LINK: UP after=%lus\r\n", (unsigned long)((now - downSince) / 1000));
    if (frozen) {
      frozen = false;
      lastTick = now;
      Serial.println("[L3] POLICY: RUN");
      changed = true;
    }
  } else if (everUp) {
    downSince = now;
    Serial.printf("[L3] LINK: DOWN policy=%d\r\n", LINK_POLICY);
    if (LINK_POLICY == 4) {
      frozen = true;
      Serial.println("[L3] POLICY: FREEZE");
      changed = true;
    }
  }
}

const char* fsmLastError() { return lastError; }
const char* fsmScenarioName() { return SC_NAME; }
const char* fsmCommandList() { return SC_COMMANDS; }
const char* fsmStateName() { return NAMES[cur]; }
uint8_t fsmStateIndex() { return cur + 1; }
uint32_t fsmLeftS() {
  uint32_t t = timeoutMs(cur);
  return !t || elapsedMs >= t ? 0 : (t - elapsedMs + 999) / 1000;
}
bool fsmFrozen() { return frozen; }
bool fsmSafe() { return cur == PAUSED; }
bool fsmTakeLed(LedSignal& out) {
  if (!ledPending) return false;
  ledPending = false; out = ledReq; return true;
}
bool fsmTakeChanged() {
  bool v = changed; changed = false; return v;
}
void fsmToJson(JsonDocument& d) {
  d["scenario"] = SC_NAME;
  d["state"] = NAMES[cur];
  d["prev"] = NAMES[prev];
  d["cause"] = cause;
  d["left"] = fsmLeftS();
  d["safe"] = cur == PAUSED;
  d["frozen"] = frozen;
  if (cur == PAUSED) {
    d["phase"] = NAMES[pausedPhase];
    d["phase_elapsed"] = pausedElapsedMs / 1000;
  }
}
const char* fsmParamName() { return PARAM_NAME; }
int fsmParam() { return param; }
int fsmParamMin() { return PARAM_MIN; }
int fsmParamMax() { return PARAM_MAX; }
void fsmSetParam(int v) { param = v; changed = true; }

// ----- Робота №4 -----
uint8_t fsmStateCount() { return N_STATES; }
const char* fsmStateNameAt(uint8_t i) { return i < N_STATES ? NAMES[i] : ""; }
uint8_t fsmButtons(const FsmButton*& list) {
  list = BUTTONS;
  return sizeof(BUTTONS) / sizeof(BUTTONS[0]);
}
const char* fsmObjectLabel() { return OBJ_LABEL; }
const char* fsmParamLabel() { return PARAM_LABEL; }
const char* fsmParamUnit() { return PARAM_UNIT; }
