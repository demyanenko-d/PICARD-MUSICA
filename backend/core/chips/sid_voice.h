// SPDX-License-Identifier: MIT
#pragma once

// Цифровая часть голоса SID 6581/8580: огибающая и генератор с точностью до
// такта. Чистая логика без звука: ею пользуются и чип, и машина C64 (чтение
// OSC3 и ENV3).

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace soundsinth::chips {

// Разряды регистра управления голоса.
inline constexpr uint8_t kSidGate = 0x01, kSidSync = 0x02, kSidRing = 0x04, kSidTest = 0x08;
inline constexpr uint8_t kSidTri = 0x10, kSidSaw = 0x20, kSidPulse = 0x40, kSidNoise = 0x80;

class SidEnvelope {
public:
    uint8_t level() const { return level_; }
    // Уровень держится в нуле до следующего gate: голос молчит.
    bool silent() const { return hold_ && level_ == 0; }

    void gate(bool on) {
        state_ = on ? State::Attack : State::Release;
        if (on) hold_ = false;
        set_period(on ? ad_ >> 4 : sr_ & 15u);
    }
    void set_ad(uint8_t v) {
        ad_ = v;
        if (state_ != State::Release) set_period(state_ == State::Attack ? v >> 4 : v & 15u);
    }
    void set_sr(uint8_t v) {
        sr_ = v;
        if (state_ == State::Release) set_period(v & 15u);
    }
    void advance(int32_t n) {
        left_ -= n;
        while (left_ <= 0) {
            const int32_t over = left_;
            tick();
            left_ = over + period_;
        }
    }

    // Тактов вперёд без смены уровня.
    uint32_t steady() const {
        if (hold_ || (state_ == State::Decay && level_ == sustain())) return ~0u;
        const uint32_t ticks = state_ == State::Attack ? 0 : exp_period_ - exp_ - 1u;
        return ticks * static_cast<uint32_t>(period_) + static_cast<uint32_t>(left_) - 1u;
    }
    // То же, что advance, при n не больше steady().
    void skip(uint32_t n) {
        left_ -= static_cast<int32_t>(n);
        if (left_ > 0) return;
        const uint32_t ticks  = static_cast<uint32_t>(-left_) / static_cast<uint32_t>(period_) + 1u;
        left_                += static_cast<int32_t>(ticks) * period_;
        exp_                  = static_cast<uint8_t>((exp_ + ticks) % exp_period_);
    }

private:
    enum class State : uint8_t { Attack, Decay, Release };
    static constexpr uint16_t kPeriods[16] = {9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251};
    static constexpr int32_t kWrap         = 32767; // период регистра счётчика скорости, 15 разрядов

    uint8_t sustain() const { return static_cast<uint8_t>((sr_ >> 4) * 0x11u); }
    // Счётчик сравнивается с периодом на равенство: новый период меньше
    // счёта - сначала полный оборот счётчика (задержка ADSR).
    void set_period(uint32_t rate) {
        const int32_t p     = kPeriods[rate];
        const int32_t count = left_ <= period_ ? period_ - left_ : kWrap - (left_ - period_);
        left_               = count < p ? p - count : kWrap - count + p;
        period_             = p;
    }
    void tick(); // совпадение счётчика скорости

    int32_t left_       = 9; // тактов до совпадения счётчика скорости
    int32_t period_     = 9;
    uint8_t exp_        = 0;
    uint8_t exp_period_ = 1;
    uint8_t level_      = 0;
    uint8_t ad_         = 0;
    uint8_t sr_         = 0;
    State state_        = State::Release;
    bool hold_          = true;
};

// Сочетания волн: нули одной тянут вниз и соседние разряды. Таблица - по
// тетрадам входа, значению тетрады и половине выхода: веса в байтах, единица
// - старший разряд байта суммы.
using SidMixTable = const uint32_t (*)[16][2];
SidMixTable sid_mix_table(uint8_t ctrl, bool old);

// Какие разряды выхода остаются при входе x, 12 разрядов.
inline uint32_t sid_mix(SidMixTable t, uint32_t x) {
    const uint32_t* a = t[0][x & 15u];
    const uint32_t* b = t[1][x >> 4 & 15u];
    const uint32_t* c = t[2][x >> 8];
    // Старшие разряды четырёх байтов - в разряды 0-3.
    auto tops = [](uint32_t s) { return ((s >> 7 & 0x01010101u) * 0x01020408u) >> 24 & 15u; };
    return tops(a[0] + b[0] + c[0]) << 4 | tops(a[1] + b[1] + c[1]) << 8 | 15u;
}

// Те же ответы готовыми: общие для чипов файла. Мест - сколько дали памяти;
// сочетание без места считается по sid_mix. У треугольника с меандром вход
// чётный: в таблице сразу уровни ЦАП по половине входа. У прочих - байт на
// вход, разряды 4-11 ответа.
class SidMixes {
public:
    static constexpr uint32_t kSlots  = 4;
    static constexpr uint32_t kInputs = 4096;

    static constexpr size_t bytes(uint32_t slots) { return sizeof(SidMixes) + slots * size_t{kInputs}; }
    // Место под таблицы - следом за объектом.
    explicit SidMixes(size_t memory)
        : slots_(memory < bytes(1) ? 0 : std::min<uint32_t>(kSlots, static_cast<uint32_t>((memory - sizeof(SidMixes)) / kInputs))) {}
    static bool levels(uint32_t ctrl) { return (ctrl & 0xf0u) == (kSidTri | kSidPulse); }
    // nullptr - места нет. now - такт чипа, dac - его ЦАП волны: старшие 6
    // разрядов, за ними младшие.
    const uint8_t* find(uint8_t ctrl, bool old, uint32_t now, const int16_t (&dac)[2][64]) {
        const auto tag = static_cast<uint8_t>((ctrl & 0x70u) | (old ? 1u : 0u));
        for (uint32_t i = 0; i < slots_; ++i) {
            if (tag_[i] != tag) continue;
            used_[i] = now;
            return table(i);
        }
        return slots_ != 0 ? make(tag, now, dac) : nullptr;
    }

private:
    uint8_t* table(uint32_t i) { return reinterpret_cast<uint8_t*>(this + 1) + i * kInputs; }
    const uint8_t* make(uint8_t tag, uint32_t now, const int16_t (&dac)[2][64]);

    uint32_t slots_;
    uint32_t used_[kSlots] = {}; // такт последнего обращения
    uint8_t tag_[kSlots]   = {};
};

struct SidOsc {
    static constexpr uint32_t kMask  = 0xffffff;
    static constexpr uint32_t kMsb   = 0x800000;
    static constexpr uint32_t kClock = 0x080000; // подъём этого разряда сдвигает шум

    uint32_t acc   = 0x555555; // после включения питания
    uint32_t freq  = 0;
    uint32_t noise = 0x7ffff8;
    uint32_t pw    = 0; // 12 разрядов
    uint8_t ctrl   = 0;

    // Выход шума, 12 разрядов: старшие 8 - разряды регистра.
    uint32_t noise_out() const { return noise_bits(noise); }
    static uint32_t noise_bits(uint32_t n);
    // Выход волны, 12 разрядов; ring - фаза источника кольцевой модуляции,
    // old - 6581. Волна не выбрана - 0: что держится на входе ЦАП, знает
    // хозяин.
    uint32_t wave(uint32_t ring, bool old) const {
        const uint32_t kind = ctrl >> 4;
        return (kind & (kind - 1u)) != 0 ? mixed(ring, old) : simple(ring);
    }
    // Треугольник фазы p; flip - разряд, которым кольцо его переворачивает.
    static uint32_t triangle(uint32_t p, uint32_t flip) {
        const auto down = static_cast<uint32_t>(static_cast<int32_t>((p ^ flip) << 8) >> 31);
        return (p ^ down) >> 11 & 0xffeu;
    }
    // Волны, соединённые по И; одна - как есть.
    uint32_t simple(uint32_t ring) const {
        if ((ctrl & 0xf0u) == 0) return 0;
        uint32_t out = 0xfff;
        if ((ctrl & kSidTri) != 0) {
            // С пилой треугольник не переворачивается.
            out = (ctrl & kSidSaw) != 0 ? acc >> 11 & 0xffeu : triangle(acc, (ctrl & kSidRing) != 0 ? ~ring & kMsb : 0);
        }
        if ((ctrl & kSidSaw) != 0) out &= acc >> 12;
        if ((ctrl & (kSidPulse | kSidTest)) == kSidPulse && (acc >> 12) < pw) out = 0;
        if ((ctrl & kSidNoise) != 0) out &= noise_out();
        return out;
    }
    uint32_t mixed(uint32_t ring, bool old) const;
    // Фаза через n тактов по inc без сбросов; регистр шума - за ней.
    void run(uint32_t inc, uint32_t n) {
        const uint32_t to = acc + inc * n;
        for (uint32_t k = ((to + kClock) >> 20) - ((acc + kClock) >> 20); k != 0; --k) {
            shift(false);
        }
        acc = to & kMask;
    }
    void shift(bool test) {
        const uint32_t bit = ((noise >> 22 | (test ? 1u : 0u)) ^ noise >> 17) & 1u;
        noise              = (noise << 1 | bit) & 0x7fffffu;
    }
    // Шум вместе с другой волной: разряды выхода, прижатые ею к нулю,
    // записываются обратно в регистр.
    void write_back(uint32_t out) {
        const uint32_t w = ~out;
        noise &= ~((w & 0x800u) << 9 | (w & 0x400u) << 8 | (w & 0x200u) << 5 | (w & 0x100u) << 3 | (w & 0x080u) << 2 | (w & 0x040u) >> 1 | (w & 0x020u) >> 3 |
                   (w & 0x010u) >> 4);
    }
};

} // namespace soundsinth::chips
