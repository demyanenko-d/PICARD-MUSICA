// SPDX-License-Identifier: MIT
#pragma once

// Инструменты AdLib модуля S3M: каналы трекера на чипе OPL3 рядом с голосами
// сэмплов. Две стороны, как у VoiceLink: OplVoices ведёт тик - раздаёт
// каналам голоса чипа и шлёт записи регистров в кольцо команд, OplSound -
// звуковая сторона, чип и его сведение в шину.

#include <cstdint>

#include "core/chips/opl3_chip.h"
#include "core/config.h"
#include "core/model/instrument.h"

namespace soundsinth::engine {

class VoiceLink;

// Звуковая сторона.
struct OplSound {
    chips::Opl3Chip chip{true};
    chips::BoxRate rate;
    int32_t gain; // вес чипа в шине Q24.8
    chips::Opl3Chip::Rows rows;

    // volume - Song::opl_volume.
    explicit OplSound(uint8_t volume);
    // count пар "регистр, значение" банка bank.
    void write(uint8_t bank, const uint8_t* pairs, uint8_t count);
    void render_add(int32_t* mix_l, int32_t* mix_r, uint32_t n) { chip.run(rate, rows, gain, mix_l, mix_r, n); }
};

// Сторона тика.
class OplVoices {
public:
    static constexpr uint8_t kVoices = chips::Opl3Chip::kChannels;

    explicit OplVoices(VoiceLink* link);

    // Канал держит голос чипа.
    bool holds(uint8_t ch) const { return voice_of_[ch] != kNone; }
    // Тембр канала; голоса у канала нет - берёт свободный, иначе отпущенный.
    void patch(uint8_t ch, const model::OplPatch& p);
    // Снятие клавиши: дальше звучит спад огибающей чипа.
    void key_off(uint8_t ch);
    // Снятие клавиши и громкость 0.
    void cut(uint8_t ch);
    void cut_all();
    // Высота и клавиша: частота ноты в миллигерцах.
    void tone(uint8_t ch, uint32_t milli_hz);
    // Громкость 0..63 и панорама 0..64: у чипа три положения. sides false - канал
    // не слышен, огибающая идёт.
    void level(uint8_t ch, uint8_t volume, uint8_t pan, bool sides);
    // Недописанная команда - в кольцо, конец тика.
    void flush();

private:
    static constexpr uint8_t kNone = 0xff;
    // Регистры голоса: пары модулятор-несущая 20, 40, 60, 80, E0, затем C0, A0, B0.
    static constexpr uint8_t kLevelMod = 2, kLevelCar = 3, kConnection = 10, kFnumLow = 11, kKeyBlock = 12, kRegs = 13;
    static constexpr uint8_t kPairs = 6; // пар в одной команде кольца

    bool keyed(uint8_t v) const { return (regs_[v][kKeyBlock] & 0x20u) != 0; }
    uint8_t allocate(uint8_t ch);
    void set(uint8_t v, uint8_t reg, uint8_t value);
    void port(uint8_t bank, uint8_t reg, uint8_t value);

    VoiceLink* link_;
    uint8_t voice_of_[SOUNDSINTH_MAX_CHANNELS]; // голос чипа канала
    uint8_t channel_of_[kVoices];               // канал голоса
    model::OplPatch patch_[kVoices] = {};
    uint8_t regs_[kVoices][kRegs]   = {}; // что записано в чип: повтор не шлётся
    uint8_t pairs_[2 * kPairs]      = {};
    uint8_t count_                  = 0;
    uint8_t bank_                   = 0;
};

} // namespace soundsinth::engine
