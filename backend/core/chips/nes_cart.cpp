// SPDX-License-Identifier: MIT
#include "core/chips/nes_cart.h"

#include <new>

#include "platform/compiler.h"

namespace soundsinth::chips {

namespace {

// Уровни - против прямоугольника 2A03 громкости 15 в шкале NesApu.
constexpr int32_t kSquare15    = 4892;
constexpr int32_t kUnit        = kSquare15 / 15; // единица громкости VRC6 и MMC5
constexpr int32_t kPcmUnit     = 140;            // ЦАП MMC5: 255 - вдвое громче 127 у 4011
constexpr uint32_t kN163Clocks = 15;             // тактов на канал N163
constexpr int32_t kN163Swing   = 15 * 15;        // размах канала N163
// Прямоугольники MMC5: шаг, с которого единица, и её длина.
constexpr uint8_t kStart[4] = {2, 2, 2, 6}, kWidth[4] = {2, 4, 8, 12};

} // namespace

void NesCart::init(uint32_t clock, uint8_t chips, uint32_t rate) {
    new (this) NesCart();
    chips_ = chips;
    out_.set_clock(clock, rate);
    mmc5_.frame = {clock / 240u, clock / 240u};
    vrc6_periods();
    for (uint32_t i = 0; i < 2; ++i) {
        mmc5_write(i * 4u, 0);
        mmc5_refresh(i);
    }
    write(kRegN163Level, 90); // 15 дБ
}

// Период пилы короче отсчёта - средний уровень её семи шагов.
int32_t NesCart::Saw::level() const {
    if (!on) return 0;
    if (!fast) return static_cast<int32_t>(acc >> 3) * 16;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 7; ++i) {
        sum += (rate * i & 0xffu) >> 3;
    }
    return static_cast<int32_t>(sum * 16u / 7u);
}

void NesCart::Saw::run(uint32_t clocks) {
    for (uint32_t n = div.run(clocks); n != 0; --n) {
        step = step == 6 ? 0 : step + 1u;
        acc  = step == 0 ? 0 : (acc + rate) & 0xffu;
    }
}

void NesCart::vrc6_periods() {
    const uint32_t shift = (vrc6_ctl_ & 4u) != 0 ? 8u : (vrc6_ctl_ & 2u) != 0 ? 4u : 0u;
    for (Pulse& p : vrc6_) {
        p.div.per = (p.period >> shift) + 1u;
        p.fast    = out_.shorter_than_sample(p.div.per * 16u);
    }
    saw_.div.per = ((saw_.period >> shift) + 1u) * 2u;
    saw_.fast    = out_.shorter_than_sample(saw_.div.per * 7u);
}

// reg - 0-3 управление (9003 - последний), 4-7 и 8-11 - 9000 и A000, 12-14 -
// B000: порядок vrc6_reg.
void NesCart::vrc6_write(uint32_t reg, uint8_t data) {
    const uint32_t ch = reg >> 2;
    if (reg == 7) {
        vrc6_ctl_ = data;
    } else if (ch == 1 || ch == 2) {
        Pulse& p = vrc6_[ch - 1u];
        switch (reg & 3u) {
            case 0:
                p.volume = data & 15;
                p.width  = (data & 0x80u) != 0 ? 16u : (data >> 4 & 7u) + 1u;
                p.start  = 16u - p.width;
                break;
            case 1:
                p.period = (p.period & 0xf00u) | data;
                break;
            case 2:
                p.period = (p.period & 0xffu) | (data & 15u) << 8;
                p.on     = (data & 0x80u) != 0;
                if (!p.on) p.step = 0;
                break;
            default:
                break;
        }
    } else if (ch == 3) {
        switch (reg & 3u) {
            case 0:
                saw_.rate = data & 0x3fu;
                break;
            case 1:
                saw_.period = (saw_.period & 0xf00u) | data;
                break;
            case 2:
                saw_.period = (saw_.period & 0xffu) | (data & 15u) << 8;
                saw_.on     = (data & 0x80u) != 0;
                if (!saw_.on) saw_.acc = saw_.step = 0;
                break;
            default:
                break;
        }
    }
    vrc6_periods();
}

void NesCart::mmc5_refresh(uint32_t i) {
    Pulse& p  = mmc5_.sq[i];
    p.volume  = mmc5_.env[i].volume();
    p.on      = mmc5_.length[i] > 0;
    p.div.per = p.period + 1u;
    p.fast    = out_.shorter_than_sample(p.div.per * 16u);
}

// Кадровый счётчик MMC5: огибающие и длины вместе, 240 раз в секунду.
void NesCart::mmc5_frame() {
    for (uint32_t i = 0; i < 2; ++i) {
        mmc5_.env[i].clock();
        if (!mmc5_.env[i].loop && mmc5_.length[i] > 0) --mmc5_.length[i];
        mmc5_refresh(i);
    }
}

void NesCart::mmc5_write(uint32_t reg, uint8_t data) {
    if (reg < 8) {
        const uint32_t i = reg >> 2;
        Pulse& p         = mmc5_.sq[i];
        switch (reg & 3u) {
            case 0:
                mmc5_.env[i].load(data);
                p.start = kStart[data >> 6];
                p.width = kWidth[data >> 6];
                break;
            case 2:
                p.period = (p.period & 0x700u) | data;
                break;
            case 3:
                p.period             = (p.period & 0xffu) | (data & 7u) << 8;
                p.step               = 0;
                mmc5_.env[i].restart = true;
                if (mmc5_.enable[i]) mmc5_.length[i] = kNesLength[data >> 3];
                break;
            default:
                break;
        }
        mmc5_refresh(i);
    } else if (reg == 0x10) {
        mmc5_.pcm_read = (data & 1u) != 0;
    } else if (reg == 0x11) {
        if (data != 0 && !mmc5_.pcm_read) mmc5_.pcm = data;
    } else if (reg == 0x15) {
        for (uint32_t i = 0; i < 2; ++i) {
            mmc5_.enable[i] = (data >> i & 1u) != 0;
            if (!mmc5_.enable[i]) mmc5_.length[i] = 0;
            mmc5_refresh(i);
        }
    }
}

void NesCart::n163_scale() {
    n163_.scale = kSquare15 * 16 * n163_.level / (kN163Swing * static_cast<int32_t>(n163_.used));
}

void NesCart::n163_write(uint32_t reg, uint8_t data) {
    N163& c    = n163_;
    c.ram[reg] = data;
    if (reg != 0x7f) return;
    const uint32_t used = (data >> 4 & 7u) + 1u;
    if (used == c.used) return;
    c.used = used;
    for (uint32_t i = 0; i < 8u - used; ++i) {
        c.sum    -= c.out[i];
        c.out[i]  = 0;
    }
    if (c.next < 8u - used) c.next = 7;
    n163_scale();
}

// Очередной канал N163: фаза в ОЗУ чипа, отсчёт - по её целой части.
SOUNDSINTH_ALWAYS_INLINE void NesCart::n163_step() {
    N163& c               = n163_;
    uint8_t* const r      = c.ram + 0x40u + c.next * 8u;
    const uint32_t freq   = r[0] | r[2] << 8 | (r[4] & 3u) << 16;
    const uint32_t length = (256u - (r[4] & 0xfcu)) << 16;
    uint32_t phase        = (r[1] | r[3] << 8 | static_cast<uint32_t>(r[5]) << 16) + freq;
    if (phase >= length) phase %= length;
    r[1]               = static_cast<uint8_t>(phase);
    r[3]               = static_cast<uint8_t>(phase >> 8);
    r[5]               = static_cast<uint8_t>(phase >> 16);
    const uint32_t at  = ((phase >> 16) + r[6]) & 0xffu;
    const int32_t v    = ((c.ram[at >> 1] >> ((at & 1u) * 4u) & 15) - 8) * (r[7] & 15);
    c.sum             += v - c.out[c.next];
    c.out[c.next]      = static_cast<int16_t>(v);
    c.next             = c.next == 8u - c.used ? 7u : c.next - 1u;
}

void NesCart::write(uint8_t reg, uint8_t data) {
    if (reg < kRegVrc6) {
        n163_write(reg, data);
    } else if (reg < kRegMmc5) {
        vrc6_write(reg - kRegVrc6, data);
    } else if (reg < kRegN163Off) {
        mmc5_write(reg - kRegMmc5, data);
    } else if (reg == kRegN163Off) {
        n163_.off = data != 0;
    } else if (reg == kRegN163Level) {
        n163_.level = data < kMaxN163Level ? data : kMaxN163Level;
        n163_scale();
    }
}

// Тактов до ближайшего события, не больше limit.
SOUNDSINTH_ALWAYS_INLINE uint32_t NesCart::until(uint32_t limit) const {
    auto near = [&limit](uint32_t t) { limit = t < limit ? t : limit; };
    if (has(kVrc6) && (vrc6_ctl_ & 1u) == 0) {
        for (const Pulse& p : vrc6_) {
            if (p.steps()) near(p.until());
        }
        if (saw_.on && !saw_.fast) near(saw_.div.left);
    }
    if (has(kMmc5)) {
        for (const Pulse& p : mmc5_.sq) {
            if (p.steps()) near(p.until());
        }
        near(mmc5_.frame.left);
    }
    if (has(kN163)) near(n163_.left);
    return limit;
}

// Каналы на clocks тактов, не дальше until().
SOUNDSINTH_ALWAYS_INLINE void NesCart::run(uint32_t clocks) {
    if (has(kVrc6) && (vrc6_ctl_ & 1u) == 0) {
        for (Pulse& p : vrc6_) {
            if (p.on) p.run(clocks);
        }
        if (saw_.on) saw_.run(clocks);
    }
    if (has(kMmc5)) {
        for (Pulse& p : mmc5_.sq) {
            p.run(clocks);
        }
        if (mmc5_.frame.run(clocks) != 0) mmc5_frame();
    }
    if (has(kN163)) {
        n163_.left -= clocks;
        if (n163_.left == 0) {
            n163_.left = kN163Clocks;
            n163_step();
        }
    }
}

// VRC6 и MMC5 против 2A03 перевёрнуты.
SOUNDSINTH_ALWAYS_INLINE int32_t NesCart::level() const {
    int32_t v = 0;
    if (has(kVrc6)) v -= (vrc6_[0].level() + vrc6_[1].level() + saw_.level()) * kUnit >> 4;
    if (has(kMmc5)) v -= ((mmc5_.sq[0].level() + mmc5_.sq[1].level()) * kUnit >> 4) + mmc5_.pcm * kPcmUnit;
    if (has(kN163) && !n163_.off) v += n163_.sum * n163_.scale >> 8;
    return v;
}

bool NesCart::render(Row* row, int16_t* out, uint32_t n) {
    uint64_t t          = out_.begin(n, row);
    const uint64_t stop = out_.last() + 1u;
    out_.put(out_.at(t), 0, level());
    while (t < stop) {
        const uint32_t step = until(static_cast<uint32_t>(stop - t));
        run(step);
        t               += step;
        const int32_t v  = level();
        if (v != out_.level(0)) out_.put(out_.at(t), 0, v);
    }
    int16_t* const to[1] = {out};
    return out_.end(to);
}

uint32_t NesCart::heard() const {
    uint32_t n = 0;
    if (has(kVrc6)) n += (vrc6_[0].sounds() ? 1u : 0u) + (vrc6_[1].sounds() ? 1u : 0u) + (saw_.on && saw_.rate != 0 ? 1u : 0u);
    if (has(kMmc5)) n += (mmc5_.sq[0].sounds() ? 1u : 0u) + (mmc5_.sq[1].sounds() ? 1u : 0u);
    if (has(kN163)) {
        for (uint32_t i = 8u - n163_.used; i < 8; ++i) {
            n += (n163_.ram[0x47u + i * 8u] & 15u) != 0 ? 1u : 0u;
        }
    }
    return n;
}

} // namespace soundsinth::chips
