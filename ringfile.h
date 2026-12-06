#pragma once
#include <Arduino.h>
#include <LittleFS.h>

// Кільцевий буфер записів однакового розміру у файлі LittleFS.
// Файл займає фіксоване місце: заголовок (16 байтів) + capacity × recSize.
//   [ magic | recSize | capacity | head | count | reserved ] [запис 0] [запис 1] … [запис capacity−1]
// head — куди писати наступний запис, count — скільки записів зараз є. Найстаріший — (head − count).
// Після перезапуску все відновлюється із заголовка. Потокобезпечність — справа того, хто викликає.
class RingFile {
 public:
  bool     begin(const char* path, uint16_t recSize, uint16_t capacity);   // відкрити або створити
  bool     push(const void* rec, bool overwrite, bool commit = true);   // overwrite=false: повний — відмова;
                                                    // commit=false — без запису заголовка (пакетом, див. commit())
  bool     read(uint16_t i, void* rec);             // i-й запис від найстарішого (0 — найстаріший)
  bool     popOldest(bool commit = true);           // прибрати найстаріший
  void     commit();                                // записати заголовок і зафіксувати файл на флеш-пам'яті
  void     clear();
  uint16_t count() const { return count_; }
  uint16_t capacity() const { return capacity_; }
  bool     ok() const { return (bool)file_; }

 private:
  bool     writeHeader();
  uint32_t offset(uint16_t slot) const { return HEADER + (uint32_t)slot * recSize_; }
  static const uint32_t MAGIC = 0x52505450;   // "PTPR" — наш формат
  static const uint16_t HEADER = 16;
  File     file_;
  uint16_t recSize_ = 0, capacity_ = 0, head_ = 0, count_ = 0;
};
