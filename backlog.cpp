#include "backlog.h"
#include "variant.h"
#include "evlog.h"
#include "ringfile.h"

static BacklogStats st = {};

#if BACKLOG_SIZE < 4 || BACKLOG_SIZE > 1000
  #error "BACKLOG_SIZE має бути 4..1000"
#endif

// ======================= Політики 1 і 2: кільце в RAM =======================
#if BACKLOG_POLICY == 1 || BACKLOG_POLICY == 2
static BacklogRec ram[BACKLOG_SIZE];
static uint16_t head = 0, count = 0;           // head — куди писати наступний запис
#if BACKLOG_POLICY == 2
[[maybe_unused]] static uint16_t stride = 1;    // приймаємо кожен stride-й запис
[[maybe_unused]] static uint32_t offered = 0;   // скільки записів запропоновано з часу проріджування
#endif

static BacklogRec& at(uint16_t i) { return ram[(head + BACKLOG_SIZE - count + i) % BACKLOG_SIZE]; }

void backlogBegin() {
  head = count = 0;
  st.capacity = BACKLOG_SIZE;
  st.stride = 1;
}

bool backlogPush(const BacklogRec& r) {
#if BACKLOG_POLICY == 2
  if (stride > 1 && ++offered % stride) {       // після проріджування — лише кожен stride-й запис
    st.dropped++;
    return false;
  }
#endif
  if (count == BACKLOG_SIZE) {
    // TODO (Л5, завдання 6): заповнений буфер — за політикою варіанта (табл. 5.11, п. 5.1.9 методички):
    //   політика 1 — витіснити найстаріший (st.dropped++, count--), і новий запис стане на його місце;
    //   політика 2 — проріджування: залишити 0-й, 2-й, 4-й … записи (ущільнювати від найстарішого:
    //                k-й збережений бере 2k-й), подвоїти stride і надалі приймати кожен stride-й запис;
    //                рядок "BUFFER: DECIMATE kept=<n> stride=<k>" і подія журналу.
#if BACKLOG_POLICY == 1
    count--;                                    // найстаріший витіснено, новий стане на місце head
    st.dropped++;
#else
    static BacklogRec tmp[(BACKLOG_SIZE + 1) / 2];
    uint16_t kept = (count + 1) / 2;
    for (uint16_t k = 0; k < kept; k++) tmp[k] = at(2 * k);   // 0-й, 2-й, 4-й … від найстарішого
    for (uint16_t k = 0; k < kept; k++) ram[k] = tmp[k];
    st.dropped += count - kept;
    head = kept % BACKLOG_SIZE;
    count = kept;
    stride *= 2;
    offered = 0;
    st.stride = stride;
    Serial.printf("BUFFER: DECIMATE kept=%u stride=%u\n", kept, stride);
    evlogAdd("BUF", "decimate kept=%u stride=%u", kept, stride);
#endif
  }
  ram[head] = r;
  head = (head + 1) % BACKLOG_SIZE;
  count++;
  st.pushed++;
  return true;
}

bool backlogPeek(BacklogRec& r) {
  if (!count) return false;
  r = at(0);
  return true;
}

void backlogPop() {
  if (!count) return;
  count--;
  st.sent++;
#if BACKLOG_POLICY == 2
  if (!count) { stride = 1; offered = 0; st.stride = 1; }   // буфер спорожнів — повна роздільність
#endif
}

void backlogClear() {
  head = count = 0;
#if BACKLOG_POLICY == 2
  stride = 1;
  offered = 0;
  st.stride = 1;
#endif
}

uint16_t backlogCount() { return count; }

// ======================= Політики 3 і 4: кільце у файлі LittleFS =======================
#elif BACKLOG_POLICY == 3 || BACKLOG_POLICY == 4
static RingFile ring;

void backlogBegin() {
  evlogLock();                                  // той самий м'ютекс, що й для журналу: одна флеш-пам'ять
  ring.begin("/backlog.bin", sizeof(BacklogRec), BACKLOG_SIZE);
  evlogUnlock();
  st.capacity = BACKLOG_SIZE;
  st.stride = 1;
  if (ring.count()) Serial.printf("BUFFER: RESTORED n=%u\n", ring.count());   // пережило перезапуск
}

bool backlogPush(const BacklogRec& r) {
  // TODO (Л5, завдання 6): заповнений буфер — за політикою варіанта (табл. 5.11):
  //   політика 3 — нове витісняє найстаріше: ring.push(&r, true) (st.dropped++, якщо буфер був повний);
  //   політика 4 — перші записи обриву цінніші: у повний буфер нове не приймається (st.dropped++, false).
#if BACKLOG_POLICY == 3
  evlogLock();                                  // той самий м'ютекс, що й для журналу: одна флеш-пам'ять
  bool wasFull = ring.count() == ring.capacity();
  bool ok = ring.push(&r, true);                // повний — затерти найстаріший
  evlogUnlock();
  if (ok) st.pushed++;
  if (!ok || wasFull) st.dropped++;
  return ok;
#else
  // Політика 4: у повний буфер нове не приймається — на флеш-пам'яті лишається початок обриву.
  // Перевіряємо до будь-якого звертання до файлу: відмова нічого не пише і не стирає.
  if (ring.count() >= ring.capacity()) {
    st.dropped++;
    return false;
  }
  evlogLock();                                  // той самий м'ютекс, що й для журналу: одна флеш-пам'ять
  bool ok = ring.push(&r, false);
  evlogUnlock();
  if (ok) st.pushed++; else st.dropped++;
  return ok;
#endif
}

bool backlogPeek(BacklogRec& r) {
  evlogLock();
  bool ok = ring.read(0, &r);
  evlogUnlock();
  return ok;
}

// Пересланий запис прибираємо з буфера, але заголовок кільця фіксуємо на флеш-пам'яті не щоразу, а раз на
// COMMIT_EVERY записів і коли буфер спорожнів: кожне фіксування — стирання сектора (≈ 0,1 с у Wokwi).
// Ціна: якщо зв'язок чи живлення зникне посеред пересилання, до COMMIT_EVERY − 1 записів після перезапуску
// буде надіслано ще раз. Дубль краще за втрату: одержувач відкине його за парою (boot, seq).
static const uint8_t COMMIT_EVERY = 8;
static uint8_t uncommitted = 0;

void backlogPop() {
  evlogLock();
  if (ring.popOldest(false)) {
    st.sent++;
    if (++uncommitted >= COMMIT_EVERY || !ring.count()) {
      ring.commit();
      uncommitted = 0;
    }
  }
  evlogUnlock();
}


void backlogClear() {
  evlogLock();
  ring.clear();
  evlogUnlock();
}

uint16_t backlogCount() { return ring.count(); }
#else
  #error "BACKLOG_POLICY має бути 1..4"
#endif

void backlogStats(BacklogStats& s) {
  s = st;
  s.count = backlogCount();
}

const char* backlogPolicyName() {
#if BACKLOG_POLICY == 1
  return "ram-drop-oldest";
#elif BACKLOG_POLICY == 2
  return "ram-decimate";
#elif BACKLOG_POLICY == 3
  return "fs-drop-oldest";
#else
  return "fs-drop-new";
#endif
}
