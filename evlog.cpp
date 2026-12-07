#include "evlog.h"
#include "variant.h"
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <esp_log.h>
#include <time.h>
#include <stdarg.h>

static SemaphoreHandle_t lock = nullptr;
static bool fsOk = false;
static uint16_t bootNo = 0;
static uint32_t bootAt = 0;               // millis() старту: у Wokwi (C3) millis() не скидається після restart
static LogStats st = {};
static void (*listener)(const LogRec&) = nullptr;

void evlogLock()   { if (lock) xSemaphoreTake(lock, portMAX_DELAY); }
void evlogUnlock() { if (lock) xSemaphoreGive(lock); }

// ---------- Час ----------
// Кількість днів від 1970-01-01 до дати (алгоритм «days from civil»): час в UTC без часових поясів.
[[maybe_unused]] static int32_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int32_t)doe - 719468;
}

void evlogTime(const LogRec& r, char* buf, size_t len) {
  if (!r.t) { buf[0] = '\0'; return; }
  time_t t = r.t;
  struct tm lt;
  localtime_r(&t, &lt);                      // пояс Europe/Kyiv задано на старті (net.cpp)
  strftime(buf, len, "%Y-%m-%d %H:%M:%S", &lt);
}

// ======================= Формати 1 і 2: текстові файли з ротацією =======================
#if EVLOG_FORMAT == 1 || EVLOG_FORMAT == 2
#if EVLOG_FORMAT == 1
static const char* const CUR = "/log.csv";
static const char* const OLD = "/log.1.csv";
static const char* const HEADER = "n;time;boot;up;src;msg";
#else
static const char* const CUR = "/log.jsonl";
static const char* const OLD = "/log.1.jsonl";
#endif
static const uint32_t FILE_MAX = 16384;      // після цього розміру — ротація: CUR → OLD
static uint16_t linesCur = 0, linesOld = 0;  // скільки подій у кожному файлі

// Рядок журналу у форматі варіанта: CSV — для людини (відкривається в табличному редакторі),
// JSON Lines — для програм.
// TODO (Л5, завдання 3): formatLine() і parseLine() для свого формату (табл. 5.5, п. 5.1.4 методички):
//   CSV:        n;ГГГГ-ММ-ДД ГГ:ХХ:СС;boot;up;src;msg   (місцевий час, evlogTime(); без часу — порожнє поле),
//               а в кожному новому файлі перший рядок — заголовок "n;time;boot;up;src;msg" (див. storeBatch());
//   JSON Lines: {"n":57,"ts":"2026-09-21T22:40:05Z","boot":5,"up":34,"src":"MQTT","msg":"lost rc=-3"}
//               (час в UTC: gmtime_r + strftime; без часу — "ts":null).
//   parseLine() розбирає рядок назад у LogRec і повертає false для рядків, що не є подіями (заголовок CSV).
//   Для CSV: місцевий час → r.t — mktime() з tm_isdst = -1; для JSON Lines: ISO-час → r.t — daysFromCivil().
// Заглушка нижче пише "n src msg" — журнал уже працює, але формат не той, що у варіанті.
static size_t formatLine(const LogRec& r, char* buf, size_t len) {
  return snprintf(buf, len, "%lu %s %s\n", (unsigned long)r.n, r.src, r.msg);
}

static bool parseLine(char* line, LogRec& r) {
  memset(&r, 0, sizeof(r));
  unsigned long n;
  int used = 0;
  if (sscanf(line, "%lu %5s %n", &n, r.src, &used) < 2) return false;
  r.n = n;
  strlcpy(r.msg, line + used, sizeof(r.msg));
  return true;
}

// Читає файл рядок за рядком (порціями по 256 байтів) і викликає fn для кожного непорожнього рядка.
template <typename F>
static void forEachLine(const char* path, F fn) {
  File f = LittleFS.open(path, "r");
  if (!f) return;
  char chunk[256], line[192];
  size_t len = 0;
  bool stop = false;
  while (!stop && f.available()) {
    int n = f.read((uint8_t*)chunk, sizeof(chunk));
    if (n <= 0) break;
    for (int i = 0; i < n && !stop; i++) {
      char c = chunk[i];
      if (c == '\n') {
        line[len] = '\0';
        if (len) stop = !fn(line);
        len = 0;
      } else if (c != '\r' && len < sizeof(line) - 1) {
        line[len++] = c;
      }
    }
  }
  f.close();
}

static uint16_t countAndLast(const char* path, uint32_t& lastN) {
  uint16_t n = 0;
  forEachLine(path, [&](char* line) {
    LogRec r;
    if (parseLine(line, r)) { n++; if (r.n > lastN) lastN = r.n; }
    return true;
  });
  return n;
}

static void openStorage() {
  linesOld = countAndLast(OLD, st.lastN);
  linesCur = countAndLast(CUR, st.lastN);
  st.records = linesOld + linesCur;
}

// Пакет подій — одним відкриттям файлу: закриття фіксує зміни на флеш-пам'яті (copy-on-write останнього
// блоку — стирання сектора, у Wokwi ≈ 100 мс), тож чим більше подій за одне закриття, тим менше стирань.
static void storeBatch(const LogRec* r, uint8_t n) {
  char buf[224];
  bool fresh = !LittleFS.exists(CUR);
  File f = LittleFS.open(CUR, "a");
  if (!f) return;
#if EVLOG_FORMAT == 1
  if (fresh) f.printf("%s\n", HEADER);       // у кожному новому файлі — заголовок колонок (println дав би \r\n)
#else
  (void)fresh;
#endif
  for (uint8_t i = 0; i < n; i++) {
    size_t len = formatLine(r[i], buf, sizeof(buf));
    f.write((const uint8_t*)buf, len);
  }
  size_t size = f.size();
  f.close();
  linesCur += n;
  if (size >= FILE_MAX) {                    // ротація: старий файл видаляємо, поточний стає старим
    LittleFS.remove(OLD);
    LittleFS.rename(CUR, OLD);
    linesOld = linesCur;
    linesCur = 0;
    st.rotations++;
    Serial.printf("LOG: ROTATED %s -> %s\n", CUR, OLD);
  }
  st.records = linesOld + linesCur;
}

static uint16_t tail(uint16_t max, uint32_t afterN, void (*cb)(const LogRec&, void*), void* ctx) {
  uint32_t total = linesOld + linesCur;
  uint32_t skip = total > max ? total - max : 0;
  uint16_t out = 0;
  auto each = [&](char* line) {
    LogRec r;
    if (!parseLine(line, r)) return true;
    if (skip) { skip--; return true; }
    if (r.n > afterN) { cb(r, ctx); out++; }
    return true;
  };
  forEachLine(OLD, each);
  forEachLine(CUR, each);
  return out;
}

static void clearStorage() {
  LittleFS.remove(OLD);
  LittleFS.remove(CUR);
  linesOld = linesCur = 0;
  st.records = 0;
}

static uint32_t storageBytes() {
  uint32_t b = 0;
  for (const char* p : { OLD, CUR }) {
    File f = LittleFS.open(p, "r");
    if (f) { b += f.size(); f.close(); }
  }
  return b;
}

// ======================= Формат 3: двійкове кільце сегментів =======================
#elif EVLOG_FORMAT == 3
// LittleFS дописує в кінець файлу дешево, а змінити середину файлу — дорого: файл — ланцюжок блоків, що
// посилаються назад, і разом зі зміненим блоком переписуються всі наступні. Тому кільце — не один файл із
// заголовком, а SEGMENTS файлів по SEG_RECS записів: дописуємо в поточний сегмент, а коли він заповнений,
// переходимо до наступного по колу — найстаріший стирається цілим файлом. Записи однакового розміру:
// i-й запис сегмента лежить за зсувом i × 64 байти, прочитати його можна без читання всього файлу.
static const uint8_t SEGMENTS = 8;
static const uint16_t SEG_RECS = 64;         // 64 × 64 байти = 4 КБ — один блок; усього 512 записів, 32 КБ
static uint8_t segCur = 0;                   // сегмент, у який дописуємо
static uint16_t segCount[SEGMENTS];          // скільки записів у кожному сегменті

[[maybe_unused]] static void segPath(uint8_t i, char* buf, size_t len) { snprintf(buf, len, "/log%u.bin", i); }

// TODO (Л5, завдання 3): кільце сегментів (п. 5.1.4 методички):
//   openStorage()  — для кожного сегмента: записів = розмір файлу / 64; поточний сегмент (segCur) — той, чий
//                    останній запис має найбільший номер n (він же st.lastN, щоб нумерація продовжилась);
//                    st.records — сума по сегментах;
//   storeBatch()   — дописати пакет у поточний сегмент ("a"; для порожнього — "w"), не більше SEG_RECS записів
//                    у сегменті; сегмент заповнено — перейти до наступного по колу, а його старі записи
//                    вважати перезаписаними (st.rotations += їх кількість, st.records −= …) і писати з нуля;
//   tail()         — від найстарішого сегмента ((segCur + 1) по колу) до поточного, пропустивши перші
//                    st.records − max записів: f.seek(номер × 64), далі послідовно; лише записи з n > afterN;
//   clearStorage() — видалити всі сегменти; storageBytes() — st.records × 64.
static const size_t REC = sizeof(LogRec);    // 64 байти

// Пройти всі сегменти: скільки в кожному записів, де останній (найбільший n) — туди й дописуємо далі.
static void openStorage() {
  char path[16];
  uint32_t best = 0;
  segCur = 0;
  st.records = 0;
  for (uint8_t i = 0; i < SEGMENTS; i++) {
    segCount[i] = 0;
    segPath(i, path, sizeof(path));
    if (!LittleFS.exists(path)) continue;    // ще не створений (перший запуск, після log clear)
    File f = LittleFS.open(path, "r");
    if (!f) continue;
    size_t size = f.size();
    uint16_t cnt = (uint16_t)min<size_t>(size / REC, SEG_RECS);
    LogRec last;
    bool lastOk = cnt && f.seek((cnt - 1) * REC) && f.read((uint8_t*)&last, REC) == REC;
    f.close();
    if (size % REC) {                        // недописаний хвіст (живлення зникло посеред запису) — відрізати,
      LogRec* keep = (LogRec*)malloc(cnt * REC + 1);   // інакше наступні записи лягли б не на межу 64 байтів
      File r = LittleFS.open(path, "r");
      size_t got = keep && r ? r.read((uint8_t*)keep, cnt * REC) : 0;
      if (r) r.close();
      File w = LittleFS.open(path, "w");
      if (w) { if (got) w.write((const uint8_t*)keep, got); w.close(); }
      free(keep);
      cnt = got / REC;
    }
    segCount[i] = cnt;
    st.records += cnt;
    if (lastOk && last.n >= best) {
      best = last.n;
      segCur = i;
    }
  }
  if (best > st.lastN) st.lastN = best;      // нумерація продовжується з останнього в журналі
}

// Дописати пакет у поточний сегмент; заповнений сегмент — перейти до наступного по колу (найстаріший
// стирається разом із файлом: відкриття з "w" обрізає його до нуля, без переписування середини).
static void storeBatch(const LogRec* r, uint8_t n) {
  char path[16];
  uint8_t done = 0;
  while (done < n) {
    if (segCount[segCur] >= SEG_RECS) {
      char from[16];
      segPath(segCur, from, sizeof(from));
      segCur = (segCur + 1) % SEGMENTS;
      uint16_t old = segCount[segCur];
      st.rotations += old;                   // стільки найстаріших подій перезаписано
      st.records -= old;
      segCount[segCur] = 0;
      segPath(segCur, path, sizeof(path));
      Serial.printf("LOG: ROTATED %s -> %s\n", from, path);
    }
    segPath(segCur, path, sizeof(path));
    File f = LittleFS.open(path, segCount[segCur] ? "a" : "w");
    if (!f) return;
    uint16_t room = SEG_RECS - segCount[segCur];
    uint8_t k = (uint8_t)min<uint16_t>(room, n - done);
    size_t w = f.write((const uint8_t*)(r + done), k * REC);
    f.close();
    uint16_t written = w / REC;
    segCount[segCur] += written;
    st.records += written;
    done += k;
    if (written < k) return;                 // флеш-пам'ять заповнена — решту пакета втрачено
  }
}

// Від найстарішого сегмента до поточного; перші st.records − max записів пропускаємо без читання —
// прямий доступ: f.seek(номер × 64).
static uint16_t tail(uint16_t max, uint32_t afterN, void (*cb)(const LogRec&, void*), void* ctx) {
  uint32_t skip = st.records > max ? st.records - max : 0;
  uint16_t out = 0;
  char path[16];
  for (uint8_t k = 1; k <= SEGMENTS; k++) {
    uint8_t i = (segCur + k) % SEGMENTS;     // k = SEGMENTS — сам поточний, він останній
    uint16_t cnt = segCount[i];
    if (!cnt) continue;
    if (skip >= cnt) { skip -= cnt; continue; }
    segPath(i, path, sizeof(path));
    File f = LittleFS.open(path, "r");
    if (!f) continue;
    f.seek(skip * REC);
    LogRec r;
    for (uint16_t j = skip; j < cnt && f.read((uint8_t*)&r, REC) == REC; j++) {
      if (r.n > afterN) { cb(r, ctx); out++; }
    }
    f.close();
    skip = 0;
  }
  return out;
}

static void clearStorage() {
  char path[16];
  for (uint8_t i = 0; i < SEGMENTS; i++) {
    segPath(i, path, sizeof(path));
    if (LittleFS.exists(path)) LittleFS.remove(path);
    segCount[i] = 0;
  }
  segCur = 0;
  st.records = 0;
}

static uint32_t storageBytes() { return (uint32_t)st.records * REC; }
#else
  #error "EVLOG_FORMAT має бути 1..3"
#endif

// ======================= Спільна частина =======================
// ---------- Пакетний запис ----------
// Запис у флеш-пам'ять — найповільніша операція в прошивці: закриття файлу після дописування — це стирання
// сектора (у Wokwi ≈ 100 мс на подію). І поки йде стирання, ESP-IDF вимикає кеш флеш-пам'яті й призупиняє
// планувальник: на одноядерних S2 і C3 стоїть увесь процесор — loop(), mqtt, веб-сервер. Окрема задача запису
// тут не допомогла б. Допомагає одне — писати рідше: evlogAdd() кладе подію в пакет у RAM, а evlogUpdate()
// з loop() записує пакет одним відкриттям файлу — через BATCH_MS після першої події пакета або коли пакет
// заповнився. Ціна: події, що ще в пакеті, пропадуть, якщо плата раптом втратить живлення.
static const uint8_t  BATCH_MAX = 16;        // 16 × 64 = 1 КБ у RAM
static const uint32_t BATCH_MS  = 1000;      // не довше стільки подія чекає запису
static LogRec batch[BATCH_MAX];
static uint8_t batchLen = 0;
static uint32_t batchSince = 0;

static void writeBatch() {                   // викликати під м'ютексом
  if (!batchLen) return;
  storeBatch(batch, batchLen);
  st.batches++;
  batchLen = 0;
}

void evlogUpdate(uint32_t now) {
  now = millis();
  evlogLock();
  if (batchLen && now - batchSince >= BATCH_MS) writeBatch();
  evlogUnlock();
}

void evlogFlush() {
  evlogLock();
  writeBatch();
  evlogUnlock();
}

bool evlogBegin(uint16_t boot, uint32_t bootMs) {
  lock = xSemaphoreCreateMutex();
  bootNo = boot;
  bootAt = bootMs;
  uint32_t t0 = millis();
  // Порожня флеш-пам'ять (перший запуск, новий запуск симуляції) не монтується: ESP-IDF
  // друкує помилку «Corrupted dir pair». Для нас це очікувано — вимикаємо її і форматуємо самі.
  esp_log_level_set("esp_littlefs", ESP_LOG_NONE);
  fsOk = LittleFS.begin(false);
  if (!fsOk) {
    fsOk = LittleFS.format() && LittleFS.begin(false);
    Serial.printf("FS: FORMATTED %s t=%lums\n", fsOk ? "OK" : "FAIL", (unsigned long)(millis() - t0));
  }
  esp_log_level_set("esp_littlefs", ESP_LOG_ERROR);
  if (!fsOk) return false;
  openStorage();
  Serial.printf("FS: MOUNTED total=%u used=%u t=%lums\n", (unsigned)LittleFS.totalBytes(),
                (unsigned)LittleFS.usedBytes(), (unsigned long)(millis() - t0));
  Serial.printf("LOG: %s records=%u last=%lu\n", evlogFormatName(), st.records, (unsigned long)st.lastN);
  return true;
}

bool evlogFsOk() { return fsOk; }

void evlogFsInfo(uint32_t& total, uint32_t& used) {
  total = fsOk ? LittleFS.totalBytes() : 0;
  used = fsOk ? LittleFS.usedBytes() : 0;
}

void evlogAdd(const char* src, const char* fmt, ...) {
  if (!fsOk) return;
  LogRec r;
  memset(&r, 0, sizeof(r));
  time_t now = time(nullptr);
  r.t = now > 1700000000 ? (uint32_t)now : 0;   // годинник ще не йде — часу немає
  r.up = (millis() - bootAt) / 1000;
  r.boot = bootNo;
  strlcpy(r.src, src, sizeof(r.src));
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(r.msg, sizeof(r.msg), fmt, ap);
  va_end(ap);
#if EVLOG_FORMAT == 1
  for (char* p = r.msg; *p; p++) if (*p == ';' || *p == '\n') *p = ',';   // роздільник CSV — лише між полями
#endif
  evlogLock();
  r.n = ++st.lastN;
  st.added++;
  if (!batchLen) batchSince = millis();      // перша подія пакета — відлік BATCH_MS
  batch[batchLen++] = r;
  if (batchLen == BATCH_MAX) writeBatch();   // пакет заповнився — записати зараз
  evlogUnlock();
  if (listener) listener(r);                 // сторінка отримає подію одразу, не чекаючи запису
}

void evlogOnAdd(void (*fn)(const LogRec& r)) { listener = fn; }

// Останні події: спершу з флеш-пам'яті, потім ще не записані (пакет у RAM) — вони найновіші. Без пакета
// сторінка, відкрита в невдалу мить, не побачила б подій останньої секунди ні в журналі, ні наживо.
uint16_t evlogTail(uint16_t max, uint32_t afterN, void (*cb)(const LogRec& r, void* ctx), void* ctx) {
  if (!fsOk) return 0;
  evlogLock();
  uint16_t fromBatch = batchLen < max ? batchLen : max;
  uint16_t n = max > fromBatch ? tail(max - fromBatch, afterN, cb, ctx) : 0;
  for (uint8_t i = batchLen - fromBatch; i < batchLen; i++) {
    if (batch[i].n > afterN) { cb(batch[i], ctx); n++; }
  }
  evlogUnlock();
  return n;
}

void evlogClear() {
  if (!fsOk) return;
  evlogLock();
  batchLen = 0;                              // і те, що ще не записано
  clearStorage();                            // номер подій не скидаємо: він наскрізний
  evlogUnlock();
}

void evlogStats(LogStats& s, bool withBytes) {
  evlogLock();
  s = st;
  s.bytes = fsOk && withBytes ? storageBytes() : 0;
  evlogUnlock();
}

const char* evlogFormatName() {
#if EVLOG_FORMAT == 1
  return "csv";
#elif EVLOG_FORMAT == 2
  return "jsonl";
#else
  return "ring";
#endif
}
