#include "ringfile.h"

struct Header {
  uint32_t magic;
  uint16_t recSize, capacity, head, count;
  uint32_t reserved;
};
static_assert(sizeof(Header) == 16, "заголовок кільця — 16 байтів");

bool RingFile::begin(const char* path, uint16_t recSize, uint16_t capacity) {
  recSize_ = recSize;
  capacity_ = capacity;
  head_ = count_ = 0;
  if (LittleFS.exists(path)) {
    file_ = LittleFS.open(path, "r+");
    Header h;
    if (file_ && file_.read((uint8_t*)&h, sizeof(h)) == sizeof(h) && h.magic == MAGIC &&
        h.recSize == recSize && h.capacity == capacity && h.head < capacity && h.count <= capacity) {
      head_ = h.head;
      count_ = h.count;
      return true;
    }
    // інший формат (стара прошивка, інший розмір запису) — створюємо заново
    if (file_) file_.close();
  }
  // Новий файл: заголовок і місце під усі записи одразу — розмір файлу далі не змінюється.
  file_ = LittleFS.open(path, "w+");
  if (!file_) return false;
  uint8_t zero[64] = {};
  uint32_t left = (uint32_t)capacity * recSize;
  writeHeader();
  file_.seek(HEADER);
  while (left) {
    size_t n = left < sizeof(zero) ? left : sizeof(zero);
    file_.write(zero, n);
    left -= n;
  }
  file_.flush();
  return true;
}

bool RingFile::writeHeader() {
  Header h = { MAGIC, recSize_, capacity_, head_, count_, 0 };
  return file_.seek(0) && file_.write((const uint8_t*)&h, sizeof(h)) == sizeof(h);
}

bool RingFile::push(const void* rec, bool overwrite, bool commitNow) {
  if (!file_) return false;
  if (count_ == capacity_ && !overwrite) return false;
  if (!file_.seek(offset(head_)) || file_.write((const uint8_t*)rec, recSize_) != recSize_) return false;
  head_ = (head_ + 1) % capacity_;
  if (count_ < capacity_) count_++;          // інакше щойно затерли найстаріший
  if (commitNow) commit();
  return true;
}

// Заголовок і flush(): LittleFS фіксує зміни копіюванням блоку (copy-on-write) — стирання сектора 4 КБ,
// найдовша операція з флеш-пам'яттю. Тому пакет записів — і лише потім одне commit().
void RingFile::commit() {
  if (!file_) return;
  writeHeader();
  file_.flush();                             // зафіксувати у флеш-пам'яті: живлення може зникнути будь-коли
}

bool RingFile::read(uint16_t i, void* rec) {
  if (!file_ || i >= count_) return false;
  uint16_t slot = (head_ + capacity_ - count_ + i) % capacity_;
  return file_.seek(offset(slot)) && file_.read((uint8_t*)rec, recSize_) == recSize_;
}

bool RingFile::popOldest(bool commitNow) {
  if (!file_ || count_ == 0) return false;
  count_--;                                  // head не змінюється: найстаріший тепер на одну позицію далі
  if (commitNow) commit();
  return true;
}

void RingFile::clear() {
  if (!file_) return;
  head_ = count_ = 0;
  writeHeader();
  file_.flush();
}
