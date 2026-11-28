#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Автомат станів «об'єкта керування» (сценарій — SCENARIO у variant.h).
// Входи: команди оператора (MQTT fsm/set або Serial), час, стан зв'язку з брокером.
// Виходи: стан (публікується в <префікс>/fsm/state) і сигнал світлодіода.

// Сигнал світлодіода: режим як Mode у ptir.ino (0 OFF, 1 ON, 2 BLINK, 3 BREATH) і яскравість, %.
// Автомат лише повідомляє, яким має бути сигнал, а вмикає його loop().
struct LedSignal {
  uint8_t mode;
  uint8_t bright;
};

void        fsmBegin();
void        fsmUpdate(uint32_t now);                        // таймери і модель; з кожного проходу loop()
bool        fsmCommand(const char* cmd, const char* arg);   // команда оператора; false — відхилено
const char* fsmLastError();                                 // чому відхилено
void        fsmLink(bool up, uint32_t now);                 // змінився стан зв'язку з брокером

const char* fsmScenarioName();
const char* fsmCommandList();                               // для help
const char* fsmStateName();
uint8_t     fsmStateIndex();                                // 1..N — для TM1637
uint32_t    fsmLeftS();                                     // до переходу за часом, с (0 — такого немає)
bool        fsmFrozen();                                    // політика 4: таймери зупинені
bool        fsmSafe();                                      // діє безпечний режим

bool        fsmTakeLed(LedSignal& out);                     // новий сигнал світлодіода (після переходу)
bool        fsmTakeChanged();                               // стан змінився — треба опублікувати
void        fsmToJson(JsonDocument& doc);                   // вміст <префікс>/fsm/state

const char* fsmParamName();                                 // параметр сценарію в config/set
int         fsmParam();
int         fsmParamMin();
int         fsmParamMax();
void        fsmSetParam(int v);                             // межі перевіряє той, хто викликає

// ----- Додано в роботі №4: опис автомата для Home Assistant (MQTT Discovery) -----
// Кнопка HA для команди автомата: id — частина entity_id, payload — що надсилається в fsm/set.
struct FsmButton {
  const char* id;
  const char* payload;
  const char* label;       // назва кнопки в HA
};

uint8_t     fsmStateCount();
const char* fsmStateNameAt(uint8_t i);                      // назви станів — варіанти сенсора enum
uint8_t     fsmButtons(const FsmButton*& list);             // кнопки команд сценарію
const char* fsmObjectLabel();                               // назва об'єкта українською ("Світлофор")
const char* fsmParamLabel();                                // назва параметра сценарію українською
const char* fsmParamUnit();                                 // одиниця параметра: "s" або "%"
