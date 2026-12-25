// SPDX-License-Identifier: MIT
#pragma once

// YM5 и YM6 с эффектами таймеров Atari ST: SID-голос (громкость канала
// переключается между значением и нулём), ударные (отсчёты в громкость),
// Sinus SID и sync buzzer (перезапуск огибающей). Правила - AY_Emul
// (YM6_Extra_GetRegisters) и ST-Sound; ZXTune эффектов не играет. Записи
// таймера - между кадрами, поэтому трек играется по ходу, как машины
// (chiptune_emu), а не переводится в журнал при загрузке.

#include <cstdint>

#include "core/chiptune/cmd_sink.h"
#include "core/chiptune/dump.h"

namespace soundsinth::chiptune {

class YmFx {
public:
    // Байт памяти под данные файла: распакованное или сам файл.
    static uint32_t need(const uint8_t* d, uint32_t size);
    // mem - need() байт, живёт дольше объекта; work - на время распаковки.
    bool open(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t cap, Lh5Work& work);
    // Кадр: регистры и записи таймеров.
    void frame(const CmdSink& sink);
    uint32_t period_samples() const { return period_; }
    // Кадров: песня и ещё раз её петля.
    uint32_t periods() const { return dump_.frames() * 2u - (dump_.loop() < dump_.frames() ? dump_.loop() : 0u); }
    const Dump& dump() const { return dump_; }

private:
    enum class Fx : uint8_t { Sid = 0, Drum = 1, Sinus = 2, Buzzer = 3 };
    // Таймер: эффект на канале. Время - в долях 1 / kMfpHz отсчёта выхода.
    struct Slot {
        Fx type         = Fx::Sid;
        uint8_t channel = 0; // 1-3, 0 - стоит
        uint8_t param   = 0; // громкость, форма огибающей или номер ударной
        uint8_t level   = 0; // громкость канала сейчас
        uint32_t pos    = 0;
        uint32_t period = 0;
        uint32_t left   = 0; // до следующего тика
    };
    void arm(Slot& s, uint8_t code, uint8_t scale, uint8_t count, ChipRegs& out);
    void tick(Slot& s, uint32_t sample, uint32_t phase, const CmdSink& sink);
    uint8_t drum_level(uint8_t v) const;

    Dump dump_;
    Slot slot_[2];
    uint8_t prev_[kAySoundRegs] = {};
    bool first_                 = true;
    uint32_t rest_              = 0; // остаток отсчётов кадра, в 1 / rate
    uint32_t period_            = 0;
};

} // namespace soundsinth::chiptune
