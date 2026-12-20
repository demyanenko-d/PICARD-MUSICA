// SPDX-License-Identifier: MIT
#pragma once

// Живой AY на чтении: плата отвечает на #FFFD регистром выбранного чипа.
// Ответ обязан лежать до чтения, поэтому тень регистров ведёт обработчик
// записи шины: ay_port_write лежит в SRAM и читает только ОЗУ.

#include <cstdint>

#include "platform/compiler.h"

#include "machine/live/live_tap.h"

namespace machine::live {

inline constexpr uint8_t kAyPort = 0xfd;
// Чипов у TurboSound; регистров SSG у чипа (заголовок шины ядро чипа не
// включает, равенство с AyChip::kRegs проверяет ay_live.cpp).
inline constexpr uint32_t kAyChips         = 2;
inline constexpr uint32_t kAyRegs          = 16;
inline constexpr uint8_t kAyRegMixer       = 7;     // разряды 6, 7 - порты A, B на вывод
inline constexpr uint8_t kAyRegPortA       = 14;    // порт B - следующий
inline constexpr uint8_t kAyMixerPortInBit = 0x40u; // порт A; порт B - на разряд выше

struct AyPort {
    // Всё с нуля: объект лежит в .bss.
    volatile uint8_t mode           = 0;     // AY_EMULATION; 0 - записи не разбираются
    uint8_t chip                    = 0;     // выбранный чип TurboSound
    bool status                     = false; // TurboSound FM: на чтении состояние YM2203
    uint8_t reg[kAyChips]           = {};    // выбранный регистр чипа; от kAyRegs - не SSG
    uint8_t mask[kAyRegs]           = {};    // разряды регистра, которые чип хранит
    uint8_t regs[kAyChips][kAyRegs] = {};

    // Сброс чипов: регистры в ноль, регистр не выбран, чип первый.
    void reset() {
        chip   = 0;
        status = false;
        for (uint32_t c = 0; c < kAyChips; ++c) {
            reg[c] = 0xff;
            for (uint8_t& r : regs[c]) {
                r = 0;
            }
        }
    }

    // Запись в #FFFD; управление MultiSound - kMs* в live_tap.h.
    SOUNDSINTH_ALWAYS_INLINE void select(uint8_t data) {
        if (mode >= 3 && ms_is_control(data)) {
            chip   = ms_chip_of(data);
            status = mode == 4 && (data & kMsYmStatusOffBit) == 0;
        }
        reg[chip] = data;
    }

    // Запись в #BFFD.
    SOUNDSINTH_ALWAYS_INLINE void write(uint8_t data) {
        const uint8_t r = reg[chip];
        if (r < kAyRegs) regs[chip][r] = data & mask[r];
    }

    SOUNDSINTH_ALWAYS_INLINE uint8_t answer() const {
        // YM2203 не занят; таймеров нет, их флаги в нуле.
        if (status) return 0;
        const uint8_t r = reg[chip];
        // Вне SSG YM2203 читает ноль; AY с чужим адресом шину не ведёт.
        if (r >= kAyRegs) return mode == 4 ? 0 : 0xff;
        // Порт ввода-вывода, включённый на вход: выводы подтянуты к единице.
        if (r >= kAyRegPortA && (regs[chip][kAyRegMixer] & (kAyMixerPortInBit << (r - kAyRegPortA))) == 0) return 0xff;
        return regs[chip][r];
    }
};

extern AyPort g_ay_port;
// Страница ответов порта #FD: байт выбирает старшая половина адреса. AY -
// A15 = A14 = 1, прочие адреса отвечают #FF. Словами: заполнение - 16
// записей без вызова memset.
inline constexpr uint32_t kAyPortPageWords   = 64;
inline constexpr uint32_t kAyPortAnswerFirst = 0xc0u / 4u; // слово старшего байта 0xC0
inline constexpr uint32_t kByteToWord        = 0x01010101u;
extern uint32_t g_ay_port_page[kAyPortPageWords];

SOUNDSINTH_ALWAYS_INLINE void ay_port_publish() {
    const uint32_t v = g_ay_port.answer() * kByteToWord;
    for (uint32_t i = kAyPortAnswerFirst; i < kAyPortPageWords; ++i) {
        g_ay_port_page[i] = v;
    }
}

// Запись в #FFFD (select) или #BFFD из обработчика шины.
void ay_port_write(bool select, uint8_t data);

} // namespace machine::live
