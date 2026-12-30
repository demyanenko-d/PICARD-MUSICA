// SPDX-License-Identifier: MIT
#pragma once

// .ay формата ZXAYEMUL: блоки кода и данных Z80, INIT и прерывание. Машина
// как у ZXTune: Z80 3.5 МГц, кадр 70000 тактов (Пентагон 71680) с INT на
// 24 такта в начале, память 0x0000-0x00FF RET, 0x0100-0x3FFF RST 38h,
// дальше нули, по 0x38 EI. Порты AY Spectrum (маска 0xC002) и Amstrad CPC
// (PPI 0xF4xx, 0xF6xx), SAA1099 SAM Coupe (0x01FF - регистр, 0x00FF -
// значение), бипер - бит 4 порта 0xFE: переключения с фазой в 1/32
// отсчёта, отдельный чип 2.
// Играется песня по умолчанию из заголовка; пару Dual Core сводит
// вызывающий, по AyEmul на половину.

#include <cstdint>

#include "core/cpu/z80.h"

namespace soundsinth::chiptune {

// Запись в регистр чипа (0 - AY, 1 - SAA1099, 2 - бипер: фаза в reg,
// уровень в val, 3 - второй AY TurboSound; у AY в разрядах 8-12 - фаза
// записи в 1/32 отсчёта): отсчёт 44100 Гц от начала кадра, отсчёты не
// убывают.
struct AySink {
    void* self;
    void (*write)(void* self, uint32_t sample, uint32_t chip, uint8_t reg, uint8_t val);
};

class AyEmul {
public:
    static constexpr uint32_t kMemBytes      = 65536;
    static constexpr uint32_t kFrameTicks    = 70000; // 3.5 МГц / 50 Гц
    static constexpr uint32_t kPentagonTicks = 71680; // кадр Пентагона: 48.83 Гц
    static constexpr uint32_t kDefaultFrames = 9000;  // 180 с, если длины нет
    static constexpr uint32_t kFrameSamples  = 882;
    // Такт Z80 в отсчётах 44100 Гц: 441 / 35000.
    static constexpr uint32_t kSampleMul = 441;
    static constexpr uint32_t kSampleDiv = 35000;

    static bool sniff(const uint8_t* d, uint32_t size);
    // Dual Core (PlayerVersion 16): песни парами 0+1, 2+3 - две машины
    // разом; нечётная последняя - одна. song - любая из пары.
    static bool dual(const uint8_t* d, uint32_t song);
    // mem - kMemBytes байт памяти Z80.
    // song < 0 или за последней - песня по умолчанию (FirstSong).
    bool open(const uint8_t* d, uint32_t size, uint8_t* mem, int32_t song = -1);
    uint32_t song() const { return song_; }
    void frame(const AySink& sink);
    bool done() const { return frame_ >= length_; }
    bool cpc() const { return cpc_; }
    bool ay_used() const { return ay_used_; }
    // Выбирали второй AY TurboSound (0xFE в #FFFD).
    bool ts_used() const { return ts_used_; }
    bool saa_used() const { return saa_used_; }
    uint32_t beeper_toggles() const { return beep_toggles_; }
    // Записи бипера в приёмник: включать, когда для них заведён чип.
    void set_beeper(bool on) { beep_on_ = on; }
    uint32_t length() const { return length_; }
    uint32_t fade() const { return fade_; } // FadeLength песни, кадров; 0 - нет
    // Тактов в кадре (после open): kFrameTicks или kPentagonTicks.
    void set_frame_ticks(uint32_t ticks) { ticks_ = ticks; }
    uint32_t frame_ticks() const { return ticks_; }
    // Отсчётов в следующем кадре: у Пентагона их не целое число, дробь копится.
    uint32_t period_samples() const { return (rem_ + ticks_ * kSampleMul) / kSampleDiv; }
    // Регистры AY (chip 0 - первый, 1 - второй TurboSound).
    const uint8_t* regs(uint32_t chip) const { return regs_[chip]; }
    uint32_t songs() const { return songs_; }
    void text(bool author, char* out, uint32_t cap) const;

private:
    static uint8_t in(void* self, uint16_t port);
    static void out(void* self, uint16_t port, uint8_t v);
    bool select_reg(uint8_t reg);
    bool write_reg(uint8_t v);
    // Отсчёт текущего такта кадра в долях kSampleDiv; такт за кадром - последний.
    uint32_t sample_pos() const {
        const uint32_t at = cpu_.t < ticks_ ? cpu_.t : ticks_ - 1u;
        return rem_ + at * kSampleMul;
    }
    uint32_t sample() const;
    void beeper(bool level);
    // Поле at - BE16 со знаком от самого поля; nullptr - цель и need байт за
    // ней вне файла.
    const uint8_t* ptr(uint32_t at, uint32_t need) const;

    const uint8_t* d_ = nullptr;
    uint32_t size_    = 0;
    cpu::Z80 cpu_;
    const AySink* sink_ = nullptr;
    // AY по чипам TurboSound: регистры и адрес у каждого свои; ts_ -
    // выбранный (0xFF в #FFFD - первый, 0xFE - второй).
    uint8_t regs_[2][16]   = {};
    uint8_t reg_[2]        = {};
    uint8_t ts_            = 0;
    bool ts_used_          = false;
    bool cpc_              = false;
    bool ay_used_          = false;
    bool saa_used_         = false;
    uint8_t saa_reg_       = 0;
    uint8_t cpc_data_      = 0;
    uint8_t cpc_selector_  = 0;
    uint32_t frame_        = 0;
    uint32_t ticks_        = kFrameTicks;
    uint32_t rem_          = 0; // дробь отсчёта в начале кадра, в 1/kSampleDiv
    uint32_t length_       = 0;
    uint32_t fade_         = 0;
    uint32_t songs_        = 0;
    uint32_t song_         = 0;
    const uint8_t* title_  = nullptr;
    const uint8_t* author_ = nullptr;
    // Бипер: записи в приёмник, уровень, число переключений.
    bool beep_on_          = false;
    bool beep_level_       = false;
    uint32_t beep_toggles_ = 0;
};

} // namespace soundsinth::chiptune
