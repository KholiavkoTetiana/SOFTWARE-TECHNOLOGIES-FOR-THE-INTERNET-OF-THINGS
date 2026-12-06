#pragma once
#include <Arduino.h>
#include "variant.h"

// Home Assistant: MQTT Discovery (робота №4).
// Пристрій сам описує себе і свої сутності, і HA створює їх без ручного налаштування:
//   топік  <префікс>/homeassistant/<тип>/<префікс>/<id>/config   (retained)
//   вміст  JSON: назва, unique_id, entity_id, топіки стану й команд, пристрій, доступність.
// Публікація порційна: не більше, ніж є місця в черзі задачі mqtt.

// Набір додаткових сутностей варіанта (HA_KIT у variant.h, табл. 4.19 методички)
#define KIT_SCREEN (HA_KIT == 1 || HA_KIT == 2 || HA_KIT == 3)   // switch «Екран»
#define KIT_PAGE   (HA_KIT == 1 || HA_KIT == 4 || HA_KIT == 5)   // select «Сторінка дисплея»
#define KIT_LOCK   (HA_KIT == 2 || HA_KIT == 4 || HA_KIT == 6)   // switch «Блокування кнопки»
#define KIT_FETCH  (HA_KIT == 3 || HA_KIT == 5 || HA_KIT == 6)   // button «Оновити дані» + sensor «Дані оновлено»

#if HA_KIT < 1 || HA_KIT > 6
  #error "HA_KIT має бути 1..6"
#endif

enum class HaLink : uint8_t { UNKNOWN, ONLINE, OFFLINE };   // що HA повідомив про себе (birth / will)

struct HaStats {
  uint8_t  entities;       // скільки сутностей описує прошивка
  uint32_t announces;      // скільки разів опубліковано Discovery
  uint32_t bytes;          // сума вмісту останньої публікації
  uint16_t maxBytes;       // найбільше повідомлення
  uint32_t tookMs;         // скільки тривала остання публікація
  HaLink   ha;
};

void        haAnnounce(uint32_t delayMs = 0);   // опублікувати Discovery (після підключення, після birth HA)
void        haClear();                          // прибрати сутності: порожні retained-повідомлення
void        haUpdate(uint32_t now);             // порційна публікація: з кожного проходу loop()
bool        haTakeSync();                       // Discovery опубліковано і HA встиг підписатися — час стану
void        haStatus(const char* payload);      // вміст <префікс>/homeassistant/status: online | offline
void        haStats(HaStats& s);
const char* haLinkName(HaLink l);
void        haList();                           // команда Serial "ha list": усі сутності і розміри
const char* haDiscoveryPrefix();                // "<префікс>/homeassistant"

// ----- Додано в роботі №5 -----
const char* haWebUrl();                         // адреса сторінки пристрою (device.configuration_url)
const char* haSensorLabel();                    // назва й одиниця датчика та джерела даних — для сторінки
const char* haSensorUnit();
const char* haApiLabel();
const char* haApiUnit();
