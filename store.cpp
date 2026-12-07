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
  uint8_t stored = prefs.getUChar("crashes", 0);
  crashes = crashed ? (uint8_t)min(stored + 1, 255) : 0;
  if (crashes != stored || !prefs.isKey("crashes")) {   // лише змінене (перший запуск — створити ключ)
    prefs.putUChar("crashes", crashes);
    st.writes++;
  } else {
    st.skipped++;
  }
  safeMode = crashes >= SAFE_CRASHES;
  // TODO (Л5, завдання 2): прочитати збережений стан світлодіода ("led_mode", "led_bright") у savedMode і
  //   savedBright, якщо ключі є (prefs.isKey()); інакше вони лишаються -1.
  if (prefs.isKey("led_mode"))   savedMode = prefs.getUChar("led_mode", 0);
  if (prefs.isKey("led_bright")) savedBright = prefs.getUChar("led_bright", 0);
  Serial.printf("NVS: BOOT n=%lu crashes=%u\n", (unsigned long)boots, crashes);
  if (safeMode) Serial.printf("NVS: SAFE MODE after %u crashes: settings are not restored\n", crashes);
}

uint32_t storeBoots() { return boots; }
bool storeSafeMode() { return safeMode; }
uint8_t storeCrashes() { return crashes; }

// ---------- Світлодіод (завдання 2) ----------
bool storeLoadLed(uint8_t& mode, uint8_t& bright) {
  // TODO (Л5, завдання 2): false, якщо нічого не збережено або значення поза межами (режим 0..3, яскравість 0..100);
  //   інакше — повернути savedMode і savedBright.
  if (savedMode < 0 || savedBright < 0) return false;
  if (savedMode > 3 || savedBright > 100) return false;   // перевіряємо, як команду: могло лишитися будь-що
  mode = (uint8_t)savedMode;
  bright = (uint8_t)savedBright;
  return true;
}

// Кличуть setMode() і setBrightness() — на КОЖНУ зміну. Писати у флеш-пам'ять тут не можна: плавне
// регулювання (схема жестів 6) змінює яскравість 20 разів на секунду.
void storeSaveLed(uint8_t mode, uint8_t bright) {
  // TODO (Л5, завдання 2): відкладений запис (п. 5.1.2 методички):
  //   якщо mode і bright такі самі, як у NVS (savedMode, savedBright), — скасувати відкладений запис (ledDirty = false);
  //   інакше запам'ятати їх у ledMode, ledBright, поставити ledDirty і час зміни ledChangedAt = millis().
  if (mode == savedMode && bright == savedBright) {   // повернули як було — писати нічого
    ledDirty = false;
    return;
  }
  ledMode = mode;
  ledBright = bright;
  ledDirty = true;
  ledChangedAt = millis();                            // кожна зміна відсуває запис ще на LED_SAVE_MS
}

static void writeLed() {
  if (!opened) return;
  // TODO (Л5, завдання 2): записати лише те з двох значень, що змінилось (putUChar), рахуючи st.writes;
  //   оновити savedMode і savedBright, зняти ledDirty; рядок "NVS: SAVED led=<РЕЖИМ>/<яскравість>".
  if (ledMode != savedMode) { prefs.putUChar("led_mode", ledMode); st.writes++; } else st.skipped++;
  if (ledBright != savedBright) { prefs.putUChar("led_bright", ledBright); st.writes++; } else st.skipped++;
  savedMode = ledMode;
  savedBright = ledBright;
  ledDirty = false;
  Serial.printf("NVS: SAVED led=%s/%u\n", MODE_TEXT[ledMode & 3], ledBright);
}

void storeUpdate(uint32_t now) {
  now = millis();
  if (ledDirty && now - ledChangedAt >= LED_SAVE_MS) writeLed();
  // TODO (Л5, завдання 8): якщо crashes > 0 і від старту (bootAt) минуло STABLE_MS — записати "crashes" = 0
  //   один раз і надрукувати "NVS: STABLE crashes=0".
  if (crashes > 0 && opened && now - bootAt >= STABLE_MS) {
    crashes = 0;                             // safeMode лишається до перезапуску: налаштування вже не відновлені
    prefs.putUChar("crashes", 0);
    st.writes++;
    Serial.println("NVS: STABLE crashes=0");
  }
}

void storeFlush() {
  if (ledDirty) writeLed();
}

// ---------- Брокер (завдання 2) ----------
bool storeLoadBroker(char* host, size_t len, uint16_t& port) {
  // TODO (Л5, завдання 2): ключі "mqtt_host" (рядок) і "mqtt_port" (uint16). false — якщо ключа немає,
  //   рядок порожній чи не вміщується в len, або порт 0.
  if (!opened || !prefs.isKey("mqtt_host") || !prefs.isKey("mqtt_port")) return false;
  char buf[64];
  size_t n = prefs.getString("mqtt_host", buf, sizeof(buf));
  if (n == 0 || !buf[0] || strlen(buf) >= len) return false;
  uint16_t p = prefs.getUShort("mqtt_port", 0);
  if (p == 0) return false;
  strlcpy(host, buf, len);
  port = p;
  return true;
}

void storeSaveBroker(const char* host, uint16_t port) {
  // TODO (Л5, завдання 2): записати host і port — кожне, лише якщо значення відрізняється від збереженого
  //   (st.writes або st.skipped); рядок "NVS: SAVED broker=<host>:<port>".
  if (!opened) return;
  char old[64] = "";
  if (prefs.isKey("mqtt_host")) prefs.getString("mqtt_host", old, sizeof(old));
  if (strcmp(old, host)) { prefs.putString("mqtt_host", host); st.writes++; } else st.skipped++;
  if (!prefs.isKey("mqtt_port") || prefs.getUShort("mqtt_port", 0) != port) {
    prefs.putUShort("mqtt_port", port);
    st.writes++;
  } else {
    st.skipped++;
  }
  Serial.printf("NVS: SAVED broker=%s:%u\n", host, port);
}

void storeClearBroker() {
  // TODO (Л5, завдання 2): видалити обидва ключі (prefs.remove()); рядок "NVS: SAVED broker=default".
  if (!opened) return;
  if (prefs.isKey("mqtt_host")) { prefs.remove("mqtt_host"); st.writes++; }
  if (prefs.isKey("mqtt_port")) { prefs.remove("mqtt_port"); st.writes++; }
  Serial.println("NVS: SAVED broker=default");
}

// ---------- Конфігурація (завдання 2) ----------
bool storeLoadConfig(char* json, size_t len) {
  // TODO (Л5, завдання 2): рядок "config" (prefs.getString(key, buf, len)); true — якщо прочитано і це об'єкт JSON.
  // Тут — лише «чи схоже на об'єкт»; ключі й значення перевіряє configApply() тим самим кодом, що й команду.
  if (!opened || !prefs.isKey("config")) return false;
  size_t n = prefs.getString("config", json, len);
  if (n == 0 || !json[0]) return false;
  size_t l = strlen(json);
  return json[0] == '{' && json[l - 1] == '}';
}

void storeSaveConfig(const char* json) {
  // TODO (Л5, завдання 2): записати json у "config", якщо він відрізняється від збереженого; рядок "NVS: SAVED config".
  if (!opened) return;
  char old[256] = "";
  if (prefs.isKey("config")) prefs.getString("config", old, sizeof(old));
  if (!strcmp(old, json)) { st.skipped++; return; }
  prefs.putString("config", json);
  st.writes++;
  Serial.println("NVS: SAVED config");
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
