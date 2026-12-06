#include "store.h"
#include "variant.h"
#include <Preferences.h>
#include <nvs.h>

// Ключі NVS — до 15 символів. Типи й межі перевіряємо під час читання: у флеш-пам'яті могло
// залишитися що завгодно (стара прошивка, інша плата, недописаний запис), і довіряти цьому не можна.
static const char* const NS = "ptir";
static Preferences prefs;
static bool opened = false;
static uint32_t boots = 0;
static StoreStats st = {};

// Відкладений запис світлодіода: що записати, що вже записано, коли змінилось.
static bool ledDirty = false;
static uint8_t ledMode = 0, ledBright = 0;
static int16_t savedMode = -1, savedBright = -1;   // -1 — у NVS нічого немає
static uint32_t ledChangedAt = 0;

static const char* const MODE_TEXT[] = { "OFF", "ON", "BLINK", "BREATH" };

// Захист від циклу перезапусків (завдання 8): лічильник аварій поспіль у NVS.
static const uint8_t  SAFE_CRASHES = 3;
static const uint32_t STABLE_MS    = 60000;  // стільки пропрацювати без аварії, щоб лічильник скинувся
static uint8_t crashes = 0;
static bool safeMode = false;
static uint32_t bootAt = 0;                 // millis() старту (у Wokwi на C3 millis() не скидається після restart)

void storeBegin(bool crashed) {
  bootAt = millis();
  opened = prefs.begin(NS, false);           // false — читання і запис
  if (!opened) {                             // розділ NVS зіпсований або заповнений
    Serial.println("NVS: FAIL open");
    return;
  }
  // Приклад: лічильник запусків. Прочитати (0 — якщо ключа ще немає), збільшити, записати.
  boots = prefs.getUInt("boots", 0) + 1;
  prefs.putUInt("boots", boots);
  st.writes++;
  // TODO (Л5, завдання 8): лічильник аварій поспіль (ключ "crashes", uint8):
  //   crashed — +1 до збереженого, інакше 0; записати, лише якщо значення змінилось;
  //   safeMode = crashes >= SAFE_CRASHES, і тоді рядок "NVS: SAFE MODE after <n> crashes: settings are not restored".
  (void)crashed;
  // TODO (Л5, завдання 2): прочитати збережений стан світлодіода ("led_mode", "led_bright") у savedMode і
  //   savedBright, якщо ключі є (prefs.isKey()); інакше вони лишаються -1.
  Serial.printf("NVS: BOOT n=%lu crashes=%u\n", (unsigned long)boots, crashes);
}

uint32_t storeBoots() { return boots; }
bool storeSafeMode() { return safeMode; }
uint8_t storeCrashes() { return crashes; }

// ---------- Світлодіод (завдання 2) ----------
bool storeLoadLed(uint8_t& mode, uint8_t& bright) {
  // TODO (Л5, завдання 2): false, якщо нічого не збережено або значення поза межами (режим 0..3, яскравість 0..100);
  //   інакше — повернути savedMode і savedBright.
  (void)mode; (void)bright;
  return false;
}

// Кличуть setMode() і setBrightness() — на КОЖНУ зміну. Писати у флеш-пам'ять тут не можна: плавне
// регулювання (схема жестів 6) змінює яскравість 20 разів на секунду.
void storeSaveLed(uint8_t mode, uint8_t bright) {
  // TODO (Л5, завдання 2): відкладений запис (п. 5.1.2 методички):
  //   якщо mode і bright такі самі, як у NVS (savedMode, savedBright), — скасувати відкладений запис (ledDirty = false);
  //   інакше запам'ятати їх у ledMode, ledBright, поставити ledDirty і час зміни ledChangedAt = millis().
  (void)mode; (void)bright;
}

static void writeLed() {
  if (!opened) return;
  // TODO (Л5, завдання 2): записати лише те з двох значень, що змінилось (putUChar), рахуючи st.writes;
  //   оновити savedMode і savedBright, зняти ledDirty; рядок "NVS: SAVED led=<РЕЖИМ>/<яскравість>".
  ledDirty = false;
  (void)MODE_TEXT;
}

void storeUpdate(uint32_t now) {
  now = millis();
  if (ledDirty && now - ledChangedAt >= LED_SAVE_MS) writeLed();
  // TODO (Л5, завдання 8): якщо crashes > 0 і від старту (bootAt) минуло STABLE_MS — записати "crashes" = 0
  //   один раз і надрукувати "NVS: STABLE crashes=0".
  (void)STABLE_MS; (void)bootAt;
}

void storeFlush() {
  if (ledDirty) writeLed();
}

// ---------- Брокер (завдання 2) ----------
bool storeLoadBroker(char* host, size_t len, uint16_t& port) {
  // TODO (Л5, завдання 2): ключі "mqtt_host" (рядок) і "mqtt_port" (uint16). false — якщо ключа немає,
  //   рядок порожній чи не вміщується в len, або порт 0.
  (void)host; (void)len; (void)port;
  return false;
}

void storeSaveBroker(const char* host, uint16_t port) {
  // TODO (Л5, завдання 2): записати host і port — кожне, лише якщо значення відрізняється від збереженого
  //   (st.writes або st.skipped); рядок "NVS: SAVED broker=<host>:<port>".
  (void)host; (void)port;
}

void storeClearBroker() {
  // TODO (Л5, завдання 2): видалити обидва ключі (prefs.remove()); рядок "NVS: SAVED broker=default".
}

// ---------- Конфігурація (завдання 2) ----------
bool storeLoadConfig(char* json, size_t len) {
  // TODO (Л5, завдання 2): рядок "config" (prefs.getString(key, buf, len)); true — якщо прочитано і це об'єкт JSON.
  (void)json; (void)len;
  return false;
}

void storeSaveConfig(const char* json) {
  // TODO (Л5, завдання 2): записати json у "config", якщо він відрізняється від збереженого; рядок "NVS: SAVED config".
  (void)json;
}

// ---------- Службове ----------
void storeErase() {
  if (!opened) return;
  prefs.clear();                             // усі ключі простору "ptir", включно з лічильником запусків
  savedMode = savedBright = -1;
  ledDirty = false;
  st.writes++;
  Serial.println("NVS: ERASED");
}

void storeStats(StoreStats& s) {
  s = st;
  nvs_stats_t n;
  if (nvs_get_stats(NULL, &n) == ESP_OK) {   // NULL — розділ "nvs" за замовчуванням
    s.used = n.used_entries;
    s.free = n.free_entries;
    s.total = n.total_entries;
    s.namespaces = n.namespace_count;
  }
}

uint32_t storeGetU32(const char* key, uint32_t def) {
  return opened ? prefs.getUInt(key, def) : def;
}

void storePutU32(const char* key, uint32_t v) {
  if (!opened) return;
  if (prefs.isKey(key) && prefs.getUInt(key, ~v) == v) { st.skipped++; return; }
  prefs.putUInt(key, v);
  st.writes++;
}

size_t storeGetBlob(const char* key, void* buf, size_t len) {
  if (!opened || prefs.getBytesLength(key) != len) return 0;
  return prefs.getBytes(key, buf, len);
}

void storePutBlob(const char* key, const void* buf, size_t len) {
  if (!opened) return;
  prefs.putBytes(key, buf, len);
  st.writes++;
}
