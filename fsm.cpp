#include "fsm.h"
#include "variant.h"

// ======================= Рушій автомата (спільний для всіх сценаріїв) =======================
static uint8_t cur = 0, prev = 0;        // поточний і попередній стан
static uint32_t elapsedMs = 0;           // скільки «робочого» часу минуло в поточному стані
static uint32_t lastTick = 0;
static const char* cause = "boot";       // що спричинило останній перехід
static bool changed = true;              // треба опублікувати стан
static bool ledPending = true;           // треба застосувати сигнал світлодіода
static char lastError[48] = "";

static void go(uint8_t to, const char* why);   // перехід: визначено нижче, бо потрібні NAMES

static bool reject(const char* text) {
  strlcpy(lastError, text, sizeof(lastError));
  return false;
}

// ======================= Сценарій =======================
// TODO (Л3, завдання 4): замініть приклад нижче автоматом свого сценарію (табл. 3.20 і п. 3.5.1 методички):
//   стани і їхні назви, сигнал світлодіода в кожному стані, тривалості (timeoutMs),
//   переходи за часом (onTimeout) і за командами (onCommand), відмови з поясненням (reject),
//   безпечний стан (onSafe / onResume), модель (onTick), додаткові поля JSON (extraJson),
//   параметр сценарію для config/set (PARAM_NAME, межі, значення за замовчуванням).
//
// Приклад — «сходове реле»: натискання вмикає світло на light_s секунд; за 5 с до вимкнення
// світло блимає, попереджаючи, що скоро згасне.
static const char* SC_NAME = "stairs";
static const char* SC_COMMANDS = "press | off";
enum : uint8_t { DARK, LIT, WARN, N_STATES };
static const char* const NAMES[N_STATES] = { "DARK", "LIT", "WARN" };
static const LedSignal SIGNALS[N_STATES] = { {0, 0}, {1, 100}, {2, 100} };   // режим, яскравість
static const char* PARAM_NAME = "light_s";
static const int PARAM_MIN = 10, PARAM_MAX = 300;
static int param = 30;
static const uint32_t WARN_MS = 5000;

static uint32_t timeoutMs(uint8_t s) {
  switch (s) {
    case LIT:  return param * 1000UL - WARN_MS;
    case WARN: return WARN_MS;
    default:   return 0;                   // DARK — доки не натиснуть
  }
}
static void onTimeout() {
  if (cur == LIT) go(WARN, "timeout");
  else if (cur == WARN) go(DARK, "timeout");
}
static bool onCommand(const char* c, const char*) {
  if (!strcmp(c, "press")) {
    if (cur == LIT) { elapsedMs = 0; changed = true; }   // уже світить — відлік заново
    else go(LIT, "press");
  } else if (!strcmp(c, "off")) {
    if (cur == DARK) return reject("off: already DARK");
    go(DARK, "off");
  } else {
    return reject("unknown command");
  }
  return true;
}
static void onSafe()   { if (cur == DARK) go(LIT, "safe"); }   // без зв'язку — хай краще світить
static void onResume() {}
static void onTick(uint32_t) {}
static void extraJson(JsonDocument&) {}

// ======================= Рушій: переходи, час, політика втрати зв'язку =======================
static LedSignal ledReq = SIGNALS[0];

static void go(uint8_t to, const char* why) {
  prev = cur;
  cur = to;
  elapsedMs = 0;
  cause = why;
  changed = true;
  ledReq = SIGNALS[to];                  // дія при вході в стан: сигнал світлодіода
  ledPending = true;
  Serial.printf("FSM: %s -> %s (%s)\n", NAMES[prev], NAMES[cur], why);
}

// Політика втрати зв'язку (LINK_POLICY у variant.h, табл. 3.13 методички):
// 1 — автономно; 2 — одразу безпечний стан; 3 — безпечний стан, якщо зв'язку немає GRACE_S;
// 4 — пауза: таймери стоять, доки зв'язок не повернеться.
static bool everUp = false;     // до першого підключення зв'язок не «втрачено», його ще не було
static bool linkUp = false;
static bool safeActive = false;
[[maybe_unused]] static bool graceArmed = false;
static bool frozen = false;
static uint32_t downSince = 0;

[[maybe_unused]] static void applySafe() {
  safeActive = true;
  changed = true;
  Serial.println("POLICY: SAFE");
  onSafe();
}

[[maybe_unused]] static void applyResume() {
  safeActive = false;
  changed = true;
  Serial.println("POLICY: RESUME");
  onResume();
}

void fsmBegin() {
  cur = prev = 0;
  elapsedMs = 0;
  lastTick = millis();
  changed = ledPending = true;
  ledReq = SIGNALS[0];
  Serial.printf("FSM: scenario=%s state=%s policy=%d\n", SC_NAME, NAMES[cur], LINK_POLICY);
}

void fsmUpdate(uint32_t now) {
  uint32_t dt = now - lastTick;
  lastTick = now;
  // TODO (Л3, завдання 6): політика 3 — безпечний стан, якщо зв'язку немає довше GRACE_S.
  if (frozen) return;                    // політика 4: час у стані не йде, модель стоїть
  elapsedMs += dt;
  onTick(dt);
  uint32_t t = timeoutMs(cur);
  if (t && elapsedMs >= t) onTimeout();
}

bool fsmCommand(const char* cmd, const char* arg) {
  lastError[0] = '\0';
  if (!cmd || !*cmd) return reject("empty command");
  // "resume" знімає безпечний режим вручну (для політики 2 це єдиний шлях назад)
  if (!strcmp(cmd, "resume") && safeActive) {
    applyResume();
    return true;
  }
  return onCommand(cmd, arg);
}

// TODO (Л3, завдання 6): політика LINK_POLICY (табл. 3.13, п. 3.1.10 методички):
//   1 — лише журнал;
//   2 — одразу applySafe(); назад — тільки командою оператора resume (fsmCommand це вже вміє);
//   3 — graceArmed: applySafe(), якщо зв'язку немає GRACE_S (перевірка — у fsmUpdate());
//       коли зв'язок повернувся — скасувати відлік і, якщо безпечний режим діє, applyResume();
//   4 — frozen = true на час обриву (таймери і модель стоять), "POLICY: FREEZE" / "POLICY: RUN".
// Заглушка лише пише в журнал.
void fsmLink(bool up, uint32_t now) {
  if (up == linkUp) return;
  linkUp = up;
  if (up) {
    if (!everUp) { everUp = true; return; }   // перше підключення після старту — не «відновлення»
    Serial.printf("LINK: UP after=%lus\n", (unsigned long)((now - downSince) / 1000));
  } else {
    if (!everUp) return;
    downSince = now;
    Serial.printf("LINK: DOWN policy=%d\n", LINK_POLICY);
  }
}

const char* fsmLastError() { return lastError; }
const char* fsmScenarioName() { return SC_NAME; }
const char* fsmCommandList() { return SC_COMMANDS; }
const char* fsmStateName() { return NAMES[cur]; }
uint8_t fsmStateIndex() { return cur + 1; }
bool fsmFrozen() { return frozen; }
bool fsmSafe() { return safeActive; }

uint32_t fsmLeftS() {
  uint32_t t = timeoutMs(cur);
  if (!t) return 0;
  return elapsedMs >= t ? 0 : (t - elapsedMs + 999) / 1000;
}

bool fsmTakeLed(LedSignal& out) {
  if (!ledPending) return false;
  ledPending = false;
  out = ledReq;
  return true;
}

bool fsmTakeChanged() {
  bool c = changed;
  changed = false;
  return c;
}

void fsmToJson(JsonDocument& d) {
  d["scenario"] = SC_NAME;
  d["state"] = NAMES[cur];
  d["prev"] = NAMES[prev];
  d["cause"] = cause;
  d["left"] = fsmLeftS();
  d["safe"] = safeActive;
  d["frozen"] = frozen;
  extraJson(d);
}

const char* fsmParamName() { return PARAM_NAME; }
int fsmParam() { return param; }
int fsmParamMin() { return PARAM_MIN; }
int fsmParamMax() { return PARAM_MAX; }
void fsmSetParam(int v) { param = v; changed = true; }
