// SPDX-License-Identifier: MIT
#pragma once

// Звук картриджей NES: VRC6 (два прямоугольника и пила), MMC5 (два
// прямоугольника и ЦАП), N163 (до восьми волн по 4 разряда). По описаниям
// nesdev.org. Выход - на частоте выхода: каждый перепад - ступенька BLEP в
// своём такте, тон выше частоты выхода - средним уровнем. Каналы N163 железо
// выводит по очереди; здесь - их сумма, делённая на число каналов.

#include <cstdint>

#include "core/chips/blep.h"
#include "core/chips/nes_parts.h"

namespace soundsinth::chips {

class NesCart {
public:
    static constexpr uint32_t kMaxBatch = 64;
    using Row                           = BlepOut<1, kMaxBatch>::Row;
    // Чипы - разряды байта 0x7B заголовка NSF.
    static constexpr uint8_t kVrc6 = 0x01, kMmc5 = 0x08, kN163 = 0x10;
    // Регистры: ОЗУ N163 - 0x00-0x7F, VRC6 9000-B003, MMC5 5000-5015, звук
    // N163 выключен (не 0), громкость N163 против прямоугольника 2A03 (1/16).
    static constexpr uint8_t kRegVrc6 = 0x80, kRegMmc5 = 0x90, kRegN163Off = 0xb0, kRegN163Level = 0xb1;
    static constexpr uint32_t kRegs = 0xb2;
    static constexpr uint8_t vrc6_reg(uint16_t addr) { return static_cast<uint8_t>(kRegVrc6 | (addr >> 12 & 3u) << 2 | (addr & 3u)); }
    // Выше - перепад канала N163 не помещается в ступеньку BLEP.
    static constexpr uint8_t kMaxN163Level = 191;

    void init(uint32_t clock, uint8_t chips, uint32_t rate);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов выхода в шкале NesApu::render; row - строка разностей на
    // время вызова. false - тишина.
    bool render(Row* row, int16_t* out, uint32_t n);
    // Каналов со звуком, для телеметрии.
    uint32_t heard() const;

private:
    // Делитель: шаг через left тактов, дальше каждые per.
    struct Divider {
        uint32_t left = 1, per = 1;
        uint32_t run(uint32_t clocks) {
            if (clocks < left) {
                left -= clocks;
                return 0;
            }
            clocks               -= left;
            const uint32_t steps  = clocks / per;
            left                  = per - (clocks - steps * per);
            return steps + 1u;
        }
    };
    // Прямоугольник: 16 шагов, единица - width шагов с шага start.
    struct Pulse {
        Divider div;
        uint32_t period = 0, step = 0, start = 0, width = 0;
        int32_t volume = 0;
        bool on = false, fast = false;

        uint32_t place() const { return (step - start) & 15u; }
        bool sounds() const { return on && volume != 0 && width != 0; }
        int32_t level() const { return !sounds() ? 0 : volume * static_cast<int32_t>(fast ? width : place() < width ? 16u : 0u); }
        void run(uint32_t clocks) { step = (step + div.run(clocks)) & 15u; }
        // Тактов до перепада звучащего канала.
        uint32_t until() const { return div.left + ((place() < width ? width : 16u) - place() - 1u) * div.per; }
        bool steps() const { return sounds() && !fast && width < 16; }
    };
    struct Saw {
        Divider div;
        uint32_t period = 0, rate = 0, acc = 0, step = 0;
        bool on = false, fast = false;

        int32_t level() const;
        void run(uint32_t clocks);
    };
    struct Mmc5 {
        Pulse sq[2];
        NesEnvelope env[2];
        int32_t length[2] = {};
        bool enable[2]    = {};
        bool pcm_read     = false;
        int32_t pcm       = 0;
        Divider frame;
    };
    struct N163 {
        uint8_t ram[128] = {};
        int16_t out[8]   = {}; // выход канала, (отсчёт - 8) * громкость
        int32_t sum      = 0;
        int32_t scale    = 0; // уровень на единицу суммы, Q8
        uint32_t used    = 1; // каналов в работе, с последнего
        uint32_t next    = 7;
        uint32_t left    = 15; // тактов до следующего канала
        uint8_t level    = 0;
        bool off         = false;
    };

    bool has(uint8_t chip) const { return (chips_ & chip) != 0; }
    void vrc6_write(uint32_t reg, uint8_t data);
    void vrc6_periods();
    void mmc5_write(uint32_t reg, uint8_t data);
    void mmc5_frame();
    void mmc5_refresh(uint32_t i);
    void n163_write(uint32_t reg, uint8_t data);
    void n163_scale();
    void n163_step();
    uint32_t until(uint32_t limit) const;
    void run(uint32_t clocks);
    int32_t level() const;

    uint8_t chips_ = 0;
    Pulse vrc6_[2];
    Saw saw_;
    uint8_t vrc6_ctl_ = 0; // 9003: разряд 0 - стоп, 1 и 2 - тон в 16 и 256 раз выше
    Mmc5 mmc5_;
    N163 n163_;
    BlepOut<1, kMaxBatch> out_;
};

} // namespace soundsinth::chips
