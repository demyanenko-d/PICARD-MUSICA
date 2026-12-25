// SPDX-License-Identifier: MIT
#pragma once

// Ядро AY-3-8910 / YM2149. Счёт событиями на сетке clock/8, все периоды
// целые: тон TP, шум 2*NP, огибающая EP (32 шага; у AY соседние уровни равны).
// Перепад уровня - ступенька в дробную позицию отсчёта, точной дробью от такта.
// Тон выше половины частоты выхода звучит средним уровнем: ступенька срезала
// бы его, а переключения стоили бы сотни тысяч перепадов в секунду.
// Неслышный таймер событий не ставит, его счёт догоняется на записи.
// Батч: begin(n), run_to(такт) и write() по порядку, end(out) - каналы
// раздельно, тишина 0, полный уровень 16384 с запасом под выброс ступеньки.

#include <cstdint>

#include "core/chips/blep.h"

namespace soundsinth::chips {

// Тактовая эмулируемого AY: Пентагон.
inline constexpr uint32_t kAyClockHz = 1750000;
// Тактовая AY ZX Spectrum 128.
inline constexpr uint32_t kZx128AyHz = 1773400;

// Регистры AY-3-8910 / YM2149. Тон канала c - пара 2c (младший) и 2c + 1,
// громкость - kAyRegVolumeA + c.
enum AyReg : uint8_t {
    kAyRegNoise     = 6,
    kAyRegMixer     = 7,
    kAyRegVolumeA   = 8,
    kAyRegEnvFine   = 11,
    kAyRegEnvCoarse = 12,
    kAyRegEnvShape  = 13,
    kAyRegPortA     = 14,
    kAyRegPortB     = 15,
};
// Регистров звука - 0..13, без портов.
inline constexpr uint32_t kAySoundRegs = 14;
// R7: разряд c - тон канала c выключен, разряд 3 + c - шум (сдвиг на c).
inline constexpr uint8_t kAyMixerToneOffA  = 0x01;
inline constexpr uint8_t kAyMixerNoiseOffA = 0x08;
// Громкость: разряд 4 - уровень по огибающей.
inline constexpr uint8_t kAyVolumeEnvelope = 0x10;

class AyChip {
public:
    static constexpr uint32_t kChannels = 3;
    static constexpr uint32_t kMaxBatch = 64;
    static constexpr uint32_t kRegs     = 16;
    // Значащие разряды регистра reg < 16: так их видит чип. Без таблицы -
    // код в SRAM не читает её из флеша.
    static constexpr uint8_t reg_mask(uint32_t reg) { return ((0x202au >> reg) & 1u) != 0 ? 0x0f : ((0x0740u >> reg) & 1u) != 0 ? 0x1f : 0xff; }

    // clock_hz - вход чипа (у YM2149 с SEL в нуле - уже делённый на 2).
    // single - три выхода соединены (VGM "single output", Atari ST): общий
    // уровень по схеме ST, выход - в канале A.
    void init(uint32_t clock_hz, bool ym, uint32_t rate_hz, bool single = false);
    // Регистры в ноль, счётчики с начала, выход - тишина.
    void reset();
    // Все периоды - в 2^shift раз длиннее: делитель входа внутри микросхемы
    // (SSG YM2203), который переключают на ходу. Сетка тактов не меняется;
    // действует с текущего такта.
    void set_period_shift(uint32_t shift);

    // Строки разностей выхода на время батча, kChannels штук.
    using Row = BlepOut<kChannels, kMaxBatch>::Row;
    void begin(uint32_t n, Row* rows);
    // Досчитать события до такта units включительно; units - внутри батча
    // (не больше last_units()).
    void run_to(uint64_t units);
    // Запись в текущий момент - после событий этого такта.
    void write(uint8_t reg, uint8_t value);
    // true - в батче был хоть один ненулевой отсчёт; false - все каналы
    // молчали весь батч, сводить нечего.
    bool end(int16_t* const out[kChannels]);

    // Последний такт текущего батча.
    uint64_t last_units() const { return out_.last(); }
    // Отсчёт текущего батча, в который ложится такт units.
    uint32_t sample_at(uint64_t units) const { return out_.at(units).idx; }
    // Первый такт отсчёта sample батча: запись по номеру отсчёта.
    uint64_t units_at(uint32_t sample) const { return out_.first(sample); }
    // Такт отсчёта sample с фазой в 1/32 отсчёта.
    uint64_t units_at(uint32_t sample, uint32_t phase) const { return out_.first_at(sample, phase); }
    uint64_t now() const { return now_; }
    uint8_t reg(uint8_t r) const { return regs_[r & 0x0fu]; }
    // Каналов с уровнем ЦАП выше нуля (уровни 0 и 1 молчат), для телеметрии.
    uint32_t heard() const {
        uint32_t n = 0;
        for (uint32_t c = 0; c < kChannels; ++c) {
            const uint8_t v  = regs_[kRegVolume + c];
            n               += ((v & kVolEnv) != 0 ? env_value_ > 1 : (v & kVolMask) != 0) ? 1u : 0u;
        }
        return n;
    }
    // Неслышные таймеры - к текущему такту (для сверки состояния).
    void settle();

private:
    static constexpr uint64_t kNever = ~0ull;
    // Регистры: период шума, микшер (разряды 0-2 - тон закрыт, 3-5 - шум
    // закрыт), громкость канала с kRegVolume, период и форма огибающей.
    static constexpr uint8_t kRegNoise    = 6;
    static constexpr uint8_t kRegMixer    = 7;
    static constexpr uint8_t kRegVolume   = 8;
    static constexpr uint8_t kRegEnvLo    = 11;
    static constexpr uint8_t kRegEnvHi    = 12;
    static constexpr uint8_t kRegEnvShape = 13;
    static constexpr uint8_t kVolEnv      = 0x10; // громкость - от огибающей
    static constexpr uint8_t kVolMask     = 0x0f;

    // Уровень ЦАП канала 0..31: огибающая или громкость * 2 + 1.
    uint32_t amp(uint32_t c) const {
        const uint8_t v = regs_[kRegVolume + c];
        return (v & kVolEnv) ? static_cast<uint32_t>(env_value_) : (v & kVolMask) * 2u + 1u;
    }
    // Смесь тона и шума канала в половинках (0..4): тон выключен - 2, звучит
    // средним - 1, иначе 0 или 2; шум выключен - 1, иначе разряд регистра.
    int32_t gate(uint32_t c) const {
        const uint8_t mix   = regs_[kRegMixer];
        const int32_t tone  = (mix & (1u << c)) ? 2 : (tone_mean_[c] ? 1 : tone_[c] * 2);
        const int32_t noise = (mix & (8u << c)) ? 1 : static_cast<int32_t>(lfsr_ & 1u);
        return tone * noise;
    }

    void step_to(uint64_t t);
    void emit(uint64_t t);
    void set_tone_period(uint32_t c);
    void set_envelope_shape();
    void reset_segment();
    void env_step();
    void env_advance(uint64_t k);
    void catch_up();
    void update_activity();
    int32_t level(uint32_t c) const;
    int32_t st_level() const;
    bool single_output() const { return st_scale_ != 0; }
    // Множитель уровня одного выхода: канал на уровне 31 - full.
    static float st_scale(uint16_t full);
    void set_noise_period();
    void set_env_period();
    static uint64_t retime(uint64_t last, uint32_t period, uint64_t now, uint64_t next);

    // Поля в нуле до init(): объект с ненулевыми начальными значениями лёг бы
    // в .data целиком.
    uint64_t now_        = 0;
    const uint16_t* dac_ = nullptr;
    float st_scale_      = 0; // один выход: множитель уровня; 0 - каналы раздельно

    uint8_t regs_[kRegs] = {};
    uint8_t shift_       = 0; // множитель периодов, степень двойки

    uint32_t tone_period_[kChannels] = {};
    uint64_t tone_last_[kChannels]   = {};
    uint64_t tone_next_[kChannels]   = {};
    uint8_t tone_[kChannels]         = {};
    bool tone_mean_[kChannels]       = {};
    bool tone_on_[kChannels]         = {}; // слышен: события ставятся
    bool noise_on_                   = false;
    bool env_on_                     = false;

    uint32_t noise_period_ = 0; // в тактах, 2 * NP
    uint64_t noise_last_   = 0;
    uint64_t noise_next_   = 0;
    uint32_t lfsr_         = 0;

    uint32_t env_period_ = 0;
    uint64_t env_last_   = 0;
    uint64_t env_next_   = 0;
    uint8_t env_shape_   = 0;
    uint8_t env_segment_ = 0;
    int8_t env_value_    = 0;

    BlepOut<kChannels, kMaxBatch> out_;
};

} // namespace soundsinth::chips
