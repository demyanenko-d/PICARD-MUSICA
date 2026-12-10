// SPDX-License-Identifier: MIT
#pragma once

// Шина SPI под карту памяти: всё платформенное, что нужно протоколу.
// Определяет порт.
//
// Не из ISR: обмен блокирующий, передача сектора на 25 МГц - 164 мкс.
// Вызовов на сектор около двадцати: команда, ответ, токен и блок 512 байт.

#include <cstdint>

namespace devices::hal {

// Поднять SPI на hz, вернуть фактическую (делитель целый; опознанию карты нужны
// 100..400 кГц). Подтяжка на входах обязательна: без неё покой читается нулём.
// CS - обычный вывод: аппаратный SS снимается после каждого слова.
uint32_t spi_open(uint32_t hz);

// Сменить частоту; вернуть фактическую.
uint32_t spi_set_hz(uint32_t hz);

// Выбор карты: true - CS опущен.
void spi_select(bool on);

// Обмен одним байтом.
uint8_t spi_xfer(uint8_t out);

// Блок: на чтении выход держится idle, на записи выдаётся src.
void spi_read(uint8_t idle, uint8_t* dst, uint32_t n);
void spi_write(const uint8_t* src, uint32_t n);

} // namespace devices::hal
