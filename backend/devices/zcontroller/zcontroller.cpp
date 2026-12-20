// SPDX-License-Identifier: MIT
// Обработчики портов 0x57/0x77.

#include "devices/zcontroller/zcontroller.h"

#include "platform/hot_path.h"

#include "devices/hal/z80_ports.h"
#include "devices/sd/sd_protocol.h"
#include "devices/sd/spi_emu.h"
#include "devices/storage/storage.h"

namespace devices::zcontroller {
namespace {

// Запись в порт управления: бит SSEL, ноль выбирает карту.
constexpr uint8_t kCtrlSselBit = 0x02u;

// -1 - ещё не публиковали: первая публикация нужна при любом состоянии.
int8_t s_present_published = -1;
bool s_running             = false;

// --- Защёлка ответа ---
//
// Чтение 0x57 отдаёт результат прошлого обмена: PIO берёт ответ из
// таблицы, байт лежит заранее. Один обмен на одно обращение:
// лишний обмен на чтении превращает команду в CMD0 с аргументом 0xFF00FF00.
//
// Ячейку пишут оба обработчика. Вытесненный между обменом и записью
// положил бы свой, более ранний ответ поверх свежего: запись повторяется,
// пока ячейка не совпадёт с ответом последнего исполненного обмена.
void SOUNDSINTH_HOT_PATH(latch)(uint8_t value) {
    for (;;) {
        hal::z80_port_set_read(kPortData, value);
        const uint8_t now = sd::sd_spi_latch(storage::SdOwner::ZController);
        if (now == value) return;
        value = now;
    }
}

// --- Обработчики ---

void SOUNDSINTH_HOT_PATH(port_write_data)(uint8_t, uint8_t data) {
    // Обмен с байтом хоста; его результат - ответ на ближайшее чтение, как
    // у настоящего контроллера.
    latch(sd::sd_spi_byte(storage::SdOwner::ZController, data));
}

void SOUNDSINTH_HOT_PATH(port_write_ctrl)(uint8_t, uint8_t data) {
    // Обмена не делает, только двигает CS; защёлку не трогает: в ней результат
    // последнего обмена.
    sd::sd_spi_select(storage::SdOwner::ZController, (data & kCtrlSselBit) == 0u);
}

void SOUNDSINTH_HOT_PATH(publish_presence)(bool present) {
    const int8_t now = present ? 1 : 0;
    if (now == s_present_published) return;
    s_present_published = now;
    hal::z80_port_set_read(kPortCtrl, present ? kCtrlCardPresent : kCtrlNoCard);
}

void SOUNDSINTH_HOT_PATH(port_read_data_done)(uint8_t) {
    // Защёлкнутый байт уже ушёл на шину - запускается следующий холостой
    // обмен, его результат станет ответом на следующее чтение.
    latch(sd::sd_spi_byte(storage::SdOwner::ZController, sd::kIdleByte));
}

} // namespace

void zcontroller_init() {
    sd::sd_spi_emu_ensure_up();

    hal::z80_port_on_write(kPortData, port_write_data);
    hal::z80_port_on_write(kPortCtrl, port_write_ctrl);
    hal::z80_port_on_read_done(kPortData, port_read_data_done);

    publish_presence(storage::storage_emulator_state(storage::SdOwner::ZController).present);

    // До первого обмена защёлка пуста - отдаётся то же, что невыбранная
    // карта.
    latch(sd::kIdleByte);
    s_running = true;
}

void SOUNDSINTH_HOT_PATH(zcontroller_tick)() {
    if (!s_running) return;
    publish_presence(storage::storage_emulator_state(storage::SdOwner::ZController).present);
}

} // namespace devices::zcontroller
