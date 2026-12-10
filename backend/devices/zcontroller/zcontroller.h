// SPDX-License-Identifier: MIT
#pragma once

// Z-Controller, которым плата притворяется для хоста.
//
// Два порта, оба ведут к эмулятору карты:
//   0x57  запись - отдать байт карте (MOSI)
//         чтение - ответ карты на предыдущий обмен; сразу после чтения
//                  запускается холостой обмен (0xFF), его ответ получит
//                  следующее чтение
//   0x77  запись - бит 1 это SSEL: 0 выбирает карту, 1 снимает выбор
//         чтение - бит 1: 0 карта на месте, 1 карты нет

#include <cstdint>

namespace devices::zcontroller {

inline constexpr uint8_t kPortData = 0x57;
inline constexpr uint8_t kPortCtrl = 0x77;

// Чтение порта управления: разряд 1 - 0 карта есть (драйвер WC: IN A,(0x77) : AND 2 : RET NZ).
// Разряд 0 - ноль, 2-7 - единицы, как у рабочего контроллера на этой плате.
inline constexpr uint8_t kCtrlCardPresent = 0xfc;
inline constexpr uint8_t kCtrlNoCard      = 0xfe;

// Зарегистрировать порты. Звать после того, как шина готова принимать
// обработчики, и после storage_init(). Автоматы карт поднимает первый из
// divmmc_card_init и zcontroller_init.
void zcontroller_init();

// Признак карты в 0x77 - по снимку носителя: флешка встаёт позже, карту вынимают,
// а драйвер, увидевший "карты нет", команд не шлёт. К носителю не обращается.
void zcontroller_tick();

} // namespace devices::zcontroller
