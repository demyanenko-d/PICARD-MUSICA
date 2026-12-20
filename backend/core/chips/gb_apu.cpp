// SPDX-License-Identifier: MIT
#include "core/chips/gb_apu.h"

#include <initializer_list>

namespace soundsinth::chips {

namespace {

enum : uint8_t {
    kNr10 = 0x00,
    kNr11,
    kNr12,
    kNr13,
    kNr14,
    kNr21 = 0x06,
    kNr22,
    kNr23,
    kNr24,
    kNr30 = 0x0a,
    kNr31,
    kNr32,
    kNr33,
    kNr34,
    kNr41 = 0x10,
    kNr42,
    kNr43,
    kNr44,
    kNr50 = 0x14,
    kNr51,
    kNr52,
    kWaveRam = 0x20,
};
constexpr uint32_t kFrame = 8192;

// Шаг кадрового счётчика 0..7 по общему счёту тактов.
constexpr uint32_t frame_step(uint32_t cycles) {
    return (cycles / kFrame) & 7u;
}
// Следующий шаг кадрового счётчика длину не считает (шаг сейчас чётный).
constexpr bool next_step_skips_length(uint32_t cycles) {
    return (cycles & kFrame) == 0;
}
constexpr int8_t kDuty[4][8]   = {{-1, -1, -1, -1, -1, -1, -1, 1}, {1, -1, -1, -1, -1, -1, -1, 1}, {1, -1, -1, -1, -1, 1, 1, 1}, {-1, 1, 1, 1, 1, 1, 1, -1}};
constexpr uint8_t kDmgWave[16] = {0xac, 0xdd, 0xda, 0x48, 0x36, 0x02, 0xcf, 0x16, 0x2c, 0x04, 0xe5, 0x2c, 0xac, 0xdd, 0xda, 0x48};

} // namespace

void GbApu::init(uint32_t clock, bool cgb) {
    *this               = GbApu{};
    cgb_                = cgb;
    const uint32_t rate = clock / 64u;
    cnt_inc_            = static_cast<uint32_t>(((static_cast<uint64_t>(clock) << 16) + rate / 2u) / rate);
    s1_.channel         = 1;
    s2_.channel         = 2;
    s3_.channel         = 3;
    s3_.length_mask     = 0xff;
    s4_.channel         = 4;
    write_internal(kNr52, 0x00);
    for (uint32_t i = 0; i < 16; i++) {
        regs_[kWaveRam + i] = cgb_ ? static_cast<uint8_t>((i & 1u) != 0 ? 0xff : 0x00) : kDmgWave[i];
    }
}

bool GbApu::dac(const Sound& s) {
    return s.channel != 3 ? (s.reg[2] & 0xf8u) != 0 : (s.reg[0] & 0x80u) != 0;
}

void GbApu::tick_length(Sound& s) {
    if (!s.length_enabled) return;
    s.length = (s.length + 1u) & s.length_mask;
    if (s.length == 0) {
        s.on              = false;
        s.length_counting = false;
    }
}

int32_t GbApu::next_sweep(Sound& s) const {
    s.sweep_neg_used = s.sweep_dir < 0;
    const int32_t f  = static_cast<int32_t>(s.frequency) + s.sweep_dir * static_cast<int32_t>(s.frequency >> s.sweep_shift);
    if (f > 0x7ff) s.on = false;
    return f;
}

void GbApu::tick_sweep(Sound& s) {
    s.sweep_count = (s.sweep_count - 1u) & 7u;
    if (s.sweep_count != 0) return;
    s.sweep_count = s.sweep_time;
    if (s.sweep_enabled && s.sweep_time > 0) {
        const int32_t f = next_sweep(s);
        if (s.on && s.sweep_shift > 0) {
            s.frequency = static_cast<uint32_t>(f);
            s.reg[3]    = static_cast<uint8_t>(s.frequency & 0xffu);
        }
        // Повторная проверка переполнения - уже с новой частотой, как у чипа.
        next_sweep(s);
    }
}

void GbApu::tick_envelope(Sound& s) {
    if (!s.env_enabled) return;
    s.env_count = (s.env_count - 1u) & 7u;
    if (s.env_count != 0) return;
    s.env_count = s.env_time;
    if (s.env_count == 0) return;
    const int32_t v = s.env_value + s.env_dir;
    if (v >= 0 && v <= 15) {
        s.env_value = v;
    } else {
        s.env_enabled = false;
    }
}

// Счётчик частоты прыжком до перехода через 0x7FF, а не по шагу на 4 такта:
// между перепадами duty состояние не меняется.
void GbApu::square(Sound& s, uint32_t cycles) {
    if (!s.on) return;
    cycles              += s.cycles_left;
    s.cycles_left        = cycles & 3u;
    uint32_t steps       = cycles >> 2;
    const uint32_t dist  = 0x800u - s.freq_counter;
    if (steps < dist) {
        s.freq_counter += steps;
        return;
    }
    steps                 -= dist;
    const uint32_t period  = 0x800u - s.frequency;
    s.duty_count           = (s.duty_count + 1u + steps / period) & 7u;
    s.signal               = kDuty[s.duty][s.duty_count];
    s.freq_counter         = s.frequency + steps % period;
}

// Волна - по переходам, а не по шагу на 2 такта. sample_reading - был ли
// переход последним шагом; у DMG offset растёт при проходе через 0x7FF.
void GbApu::wave(Sound& s, uint32_t cycles) {
    if (!s.on) return;
    cycles         += s.cycles_left;
    s.cycles_left   = cycles & 1u;
    uint32_t steps  = cycles >> 1;
    if (steps == 0) return;
    for (;;) {
        const uint32_t dist = 0x800u - s.freq_counter;
        if (steps < dist) {
            if (!cgb_ && s.freq_counter < 0x7ffu && s.freq_counter + steps >= 0x7ffu) s.offset = (s.offset + 1u) & 0x1fu;
            s.freq_counter   += steps;
            s.sample_reading  = false;
            return;
        }
        if (!cgb_ && s.freq_counter < 0x7ffu) s.offset = (s.offset + 1u) & 0x1fu;
        steps -= dist;
        if (cgb_) s.offset = (s.offset + 1u) & 0x1fu;
        uint32_t v = regs_[kWaveRam + s.offset / 2u];
        if ((s.offset & 1u) == 0) v >>= 4;
        s.current      = (static_cast<int32_t>(v & 0x0fu) - 8) * 2;
        s.signal       = s.level != 0 ? s.current / (1 << (s.level - 1u)) : 0;
        s.freq_counter = s.frequency;
        if (steps == 0) {
            s.sample_reading = true;
            return;
        }
    }
}

uint32_t GbApu::noise_period() const {
    static constexpr uint32_t kDivisor[8] = {8, 16, 32, 48, 64, 80, 96, 112};
    return kDivisor[s4_.reg[3] & 7u] << (s4_.reg[3] >> 4);
}

void GbApu::noise(Sound& s, uint32_t cycles) {
    while (cycles > 0) {
        if (cycles < s.cycles_left) {
            s.cycles_left -= cycles;
            return;
        }
        cycles            -= s.cycles_left;
        s.cycles_left      = noise_period();
        const uint32_t fb  = ((s.lfsr >> 1) ^ s.lfsr) & 1u;
        s.lfsr             = (s.lfsr >> 1) | (fb << 14);
        if (s.noise_short) s.lfsr = (s.lfsr & ~(1u << 6)) | (fb << 6);
        s.signal = (s.lfsr & 1u) != 0 ? -1 : 1;
    }
}

void GbApu::update(uint32_t cycles) {
    if (!on_) return;
    const uint32_t old  = cycles_;
    cycles_            += cycles;
    if (old / kFrame != cycles_ / kFrame) {
        const uint32_t part = kFrame - (old & (kFrame - 1u));
        square(s1_, part);
        square(s2_, part);
        wave(s3_, part);
        noise(s4_, part);
        cycles -= part;
        switch (frame_step(cycles_)) {
            case 2:
            case 6:
                tick_sweep(s1_);
                [[fallthrough]];
            case 0:
            case 4:
                tick_length(s1_);
                tick_length(s2_);
                tick_length(s3_);
                tick_length(s4_);
                break;
            case 7:
                tick_envelope(s1_);
                tick_envelope(s2_);
                tick_envelope(s4_);
                break;
            default:
                break;
        }
    }
    square(s1_, cycles);
    square(s2_, cycles);
    wave(s3_, cycles);
    noise(s4_, cycles);
}

void GbApu::generate(int16_t* l, int16_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        cnt_val_              += cnt_inc_;
        const uint32_t cycles  = cnt_val_ >> 16;
        cnt_val_              &= 0xffffu;
        update(cycles);
        int32_t left = 0, right = 0;
        const int32_t v[4] = {s1_.on ? s1_.signal * s1_.env_value : 0, s2_.on ? s2_.signal * s2_.env_value : 0, s3_.on ? s3_.signal : 0,
                              s4_.on ? s4_.signal * s4_.env_value : 0};
        for (uint32_t c = 0; c < 4; c++) {
            if (((route_ >> (c + 4u)) & 1u) != 0) left += v[c];
            if (((route_ >> c) & 1u) != 0) right += v[c];
        }
        l[i] = static_cast<int16_t>(left * static_cast<int32_t>(vol_l_) * 64);
        r[i] = static_cast<int16_t>(right * static_cast<int32_t>(vol_r_) * 64);
    }
}

void GbApu::corrupt_wave() {
    if (cgb_) return;
    if (s3_.offset < 8) {
        regs_[kWaveRam] = regs_[kWaveRam + s3_.offset / 2u];
    } else {
        for (uint32_t i = 0; i < 4; i++) {
            regs_[kWaveRam + i] = regs_[kWaveRam + ((s3_.offset / 2u) & ~3u) + i];
        }
    }
}

// Выключение пишет регистры, запись NR52 выключает: глубина вызова - два.
// NOLINTNEXTLINE(misc-no-recursion)
void GbApu::power_off() {
    // Регистр длины NRx1: CGB стирает его записью, у DMG длина переживает
    // выключение - обнуляется только копия.
    // NOLINTNEXTLINE(misc-no-recursion): та же цепочка, что у power_off
    auto clear_length = [this](uint8_t reg) {
        if (cgb_) {
            write_internal(reg, 0x00);
        } else {
            regs_[reg] = 0;
        }
    };
    write_internal(kNr10, 0x00);
    s1_.duty = 0;
    clear_length(kNr11);
    write_internal(kNr12, 0x00);
    write_internal(kNr13, 0x00);
    write_internal(kNr14, 0x00);
    s1_.length_counting = false;
    s1_.sweep_neg_used  = false;
    clear_length(kNr21);
    write_internal(kNr22, 0x00);
    write_internal(kNr23, 0x00);
    write_internal(kNr24, 0x00);
    s2_.length_counting = false;
    write_internal(kNr30, 0x00);
    if (cgb_) write_internal(kNr31, 0x00); // у DMG NR31 не трогается совсем
    write_internal(kNr32, 0x00);
    write_internal(kNr33, 0x00);
    write_internal(kNr34, 0x00);
    s3_.length_counting = false;
    s3_.current         = 0;
    clear_length(kNr41);
    write_internal(kNr42, 0x00);
    write_internal(kNr43, 0x00);
    write_internal(kNr44, 0x00);
    s4_.length_counting = false;
    s4_.cycles_left     = noise_period();
    s1_.on = s2_.on = s3_.on = s4_.on = false;
    for (uint8_t i = kNr44 + 1u; i < kNr52; i++) {
        write_internal(i, 0x00);
    }
}

void GbApu::write(uint8_t reg, uint8_t data) {
    if (reg < kWaveRam) {
        // DMG при выключенном звуке принимает запись длины: NR11, NR21, NR31, NR41.
        const bool open = cgb_ ? reg == kNr52 : (reg == kNr52 || reg == kNr11 || reg == kNr21 || reg == kNr31 || reg == kNr41);
        if (!on_ && !open) return;
        write_internal(reg, data);
    } else if (reg < kWaveRam + 16u) {
        if (!s3_.on) {
            regs_[reg] = data;
        } else if (cgb_ || s3_.sample_reading) {
            regs_[kWaveRam + s3_.offset / 2u] = data;
        }
    }
}

// NOLINTNEXTLINE(misc-no-recursion)
void GbApu::write_internal(uint8_t reg, uint8_t data) {
    const uint8_t old = regs_[reg];
    if (on_) regs_[reg] = data;
    // Общее для записей NRx4 и NRx2. Включение длины и запуск с полной длиной
    // дают лишний шаг длины, если следующий шаг кадрового счётчика её не считает.
    auto length_on = [&](Sound& s) {
        const bool was   = s.length_enabled;
        s.length_enabled = (data & 0x40u) != 0;
        if (!was && next_step_skips_length(cycles_) && s.length_counting && s.length_enabled) tick_length(s);
    };
    auto length_trigger = [&](Sound& s) {
        if (s.length == 0 && s.length_enabled && next_step_skips_length(cycles_)) tick_length(s);
    };
    // Запуск канала (NRx4, разряд 7): длина из NRx1 (маска - ширина поля).
    auto start = [&](Sound& s, uint8_t length_mask) {
        s.on              = true;
        s.length          = s.reg[1] & length_mask;
        s.length_counting = true;
    };
    // Огибающая с начала по NRx2.
    auto start_envelope = [&](Sound& s) {
        s.env_enabled = true;
        s.env_value   = s.reg[2] >> 4;
        s.env_count   = s.env_time;
    };
    auto envelope = [&](Sound& s) {
        s.reg[2]    = data;
        s.env_value = data >> 4;
        s.env_dir   = (data & 8u) != 0 ? 1 : -1;
        s.env_time  = data & 7u;
        if (!dac(s)) s.on = false;
    };
    switch (reg) {
        case kNr10:
            s1_.reg[0]      = data;
            s1_.sweep_shift = data & 7u;
            s1_.sweep_dir   = (data & 8u) != 0 ? -1 : 1;
            s1_.sweep_time  = (data & 0x70u) >> 4;
            if ((old & 8u) != 0 && (data & 8u) == 0 && s1_.sweep_neg_used) s1_.on = false;
            break;
        case kNr11:
        case kNr21:
        case kNr41: {
            Sound& s = reg == kNr11 ? s1_ : reg == kNr21 ? s2_ : s4_;
            s.reg[1] = data;
            if (reg != kNr41 && on_) s.duty = (data & 0xc0u) >> 6;
            s.length          = data & 0x3fu;
            s.length_counting = true;
            break;
        }
        case kNr12:
        case kNr22:
        case kNr42:
            envelope(reg == kNr12 ? s1_ : reg == kNr22 ? s2_ : s4_);
            break;
        case kNr13:
            s1_.reg[3] = data;
            if (!s1_.sweep_enabled) s1_.frequency = reg_frequency(s1_);
            break;
        case kNr14:
            s1_.reg[4] = data;
            length_on(s1_);
            s1_.frequency = ((regs_[kNr14] & 7u) << 8) | s1_.reg[3];
            if ((data & 0x80u) != 0) {
                Sound& s = s1_;
                start(s, 0x3fu);
                start_envelope(s);
                s.sweep_count    = s.sweep_time;
                s.sweep_neg_used = false;
                s.signal         = 0;
                s.frequency      = reg_frequency(s);
                s.freq_counter   = s.frequency;
                s.cycles_left    = 0;
                s.duty_count     = 0;
                s.sweep_enabled  = s.sweep_shift != 0 || s.sweep_time != 0;
                if (!dac(s)) s.on = false;
                if (s.sweep_shift > 0) next_sweep(s);
                length_trigger(s);
            } else if (!s1_.sweep_enabled) {
                s1_.frequency = reg_frequency(s1_);
            }
            break;
        case kNr23:
            s2_.reg[3]    = data;
            s2_.frequency = reg_frequency(s2_);
            break;
        case kNr24:
            s2_.reg[4] = data;
            length_on(s2_);
            if ((data & 0x80u) != 0) {
                Sound& s = s2_;
                start(s, 0x3fu);
                start_envelope(s);
                s.frequency    = reg_frequency(s);
                s.freq_counter = s.frequency;
                s.cycles_left  = 0;
                s.duty_count   = 0;
                s.signal       = 0;
                if (!dac(s)) s.on = false;
                length_trigger(s);
            } else {
                s2_.frequency = reg_frequency(s2_);
            }
            break;
        case kNr30:
            s3_.reg[0] = data;
            if (!dac(s3_)) s3_.on = false;
            break;
        case kNr31:
            s3_.reg[1]          = data;
            s3_.length          = data;
            s3_.length_counting = true;
            break;
        case kNr32:
            s3_.reg[2] = data;
            s3_.level  = (data & 0x60u) >> 5;
            break;
        case kNr33:
            s3_.reg[3]    = data;
            s3_.frequency = reg_frequency(s3_);
            break;
        case kNr34:
            s3_.reg[4] = data;
            length_on(s3_);
            if ((data & 0x80u) != 0) {
                Sound& s = s3_;
                if (s.on && s.freq_counter == 0x7ff) corrupt_wave();
                start(s, 0xffu);
                s.offset         = 0;
                s.duty           = 1;
                s.duty_count     = 0;
                s.frequency      = reg_frequency(s);
                s.freq_counter   = s.frequency;
                s.cycles_left    = 6;
                s.sample_reading = false;
                if (!dac(s)) s.on = false;
                length_trigger(s);
            } else {
                s3_.frequency = reg_frequency(s3_);
            }
            break;
        case kNr43:
            s4_.reg[3]      = data;
            s4_.noise_short = (data & 8u) != 0;
            break;
        case kNr44:
            s4_.reg[4] = data;
            length_on(s4_);
            if ((data & 0x80u) != 0) {
                Sound& s = s4_;
                start(s, 0x3fu);
                start_envelope(s);
                s.freq_counter = 0;
                s.cycles_left  = noise_period();
                s.signal       = -1;
                s.lfsr         = 0x7fff;
                if (!dac(s)) s.on = false;
                length_trigger(s);
            }
            break;
        case kNr50:
            vol_l_ = data & 7u;
            vol_r_ = (data & 0x70u) >> 4;
            break;
        case kNr51:
            route_ = data;
            break;
        case kNr52:
            if ((data & 0x80u) == 0) {
                power_off();
            } else if (!on_) {
                cycles_ |= 7u * kFrame; // шаг 7: следующий - шаг 0
            }
            on_          = (data & 0x80u) != 0;
            regs_[kNr52] = data & 0x80u;
            break;
        default:
            break;
    }
}

uint32_t GbApu::heard() const {
    uint32_t n = 0;
    for (const Sound* s : {&s1_, &s2_, &s4_}) {
        n += s->on && s->env_value != 0 ? 1u : 0u;
    }
    n += s3_.on && s3_.level != 0 ? 1u : 0u;
    return n;
}

} // namespace soundsinth::chips
