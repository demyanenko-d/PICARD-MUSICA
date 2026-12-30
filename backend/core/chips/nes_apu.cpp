// SPDX-License-Identifier: MIT
#include "core/chips/nes_apu.h"

#include <cmath>
#include <cstring>
#include <new>

#include "platform/compiler.h"
#include "util/saturate.h"

namespace soundsinth::chips {

namespace {

constexpr uint8_t kDuty[4][16] = {{0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                  {0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                  {0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0},
                                  {1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}};
// Шагов фазы от шага p до смены уровня.
struct DutyRuns {
    uint8_t n[4][16];
};
constexpr DutyRuns duty_runs() {
    DutyRuns r{};
    for (uint32_t d = 0; d < 4; d++) {
        for (uint32_t p = 0; p < 16; p++) {
            uint8_t n = 1;
            while (kDuty[d][(p + n) & 15u] == kDuty[d][p]) {
                n++;
            }
            r.n[d][p] = n;
        }
    }
    return r;
}
constexpr DutyRuns kDutyRuns     = duty_runs();
constexpr uint8_t kTri[32]       = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
constexpr uint16_t kNoise[2][16] = {{4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068},
                                    {4, 8, 14, 30, 60, 88, 118, 148, 188, 236, 354, 472, 708, 944, 1890, 3778}};
constexpr uint16_t kDmc[2][16]   = {{428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54},
                                    {398, 354, 316, 298, 276, 236, 210, 198, 176, 148, 132, 118, 98, 78, 66, 50}};
constexpr int32_t kFdsBias[8]    = {0, 1, 2, 4, 0, -4, -2, -1};

// Смесители. Прямоугольники: сумма двух каналов по нелинейной таблице
// NSFPlay. Треугольник, шум и DMC - формула NESdev на выводе tnd, все три
// одной полярности (NSFPlay 2.5+), масштаб 0.95 - по замерам NSFPlay.
constexpr double kTndMaster = 8192.0 * 0.95;
// Смеситель треугольника, шума и DMC по NESdev: 159.79 / (1 / (t / 8227 +
// n / 12241 + d / 22638) + 100).
constexpr float kTndTri   = 8227.0f;
constexpr float kTndNoise = 12241.0f * 16.0f; // шум - в 1/16 уровня
constexpr float kTndDmc   = 22638.0f;
constexpr double kTndGain = 159.79;
constexpr float kTndBias  = 100.0f;
// Отсчёт FDS - столько тактов чипа.
constexpr uint32_t kFdsClocks = 8;
// Частота PAL; NTSC - всё, что дальше 1000 Гц от неё.
constexpr uint32_t kPalClockHz = 1662607u;
// Сдвиговый регистр DMC: 0x100 - пуст, 0x10000 - метка загруженного байта.
constexpr uint32_t kDmcShiftEmpty  = 0x100u;
constexpr uint32_t kDmcShiftLoaded = 0x10000u;

} // namespace

void NesApu::make_tables() {
    int32_t sq[32] = {};
    for (int32_t i = 1; i < 32; i++) {
        sq[i] = static_cast<int32_t>((8192.0 * 95.88) / (8128.0 / i + 100));
    }
    for (int32_t a = 0; a < 16; a++) {
        for (int32_t b = 0; b < 16; b++) {
            const int32_t v = sq[a + b], ref = (a + b) << 6;
            const int32_t m  = ref > 0 ? ((a << 6) * v) / ref + ((b << 6) * v) / ref : 2 * v;
            pulse_mix_[a][b] = static_cast<int16_t>(m * 4);
        }
    }
    const double vol = 2.4 * 1223.0, max_out = 32.0 * 63.0;
    for (int32_t i = 0; i < 4; i++) {
        fds_master_[i] = static_cast<int32_t>((vol / max_out) * 256.0 * 2.0 / (i + 2));
    }
}

void NesApu::init(uint32_t clock, bool fds, RomRead rom, uint32_t rate) {
    new (this) NesApu();
    make_tables();
    rom_     = rom;
    has_fds_ = fds;
    pal_     = (clock > kPalClockHz ? clock - kPalClockHz : kPalClockHz - clock) <= 1000u;
    out_.set_clock(clock, rate);
    fs_length_  = pal_ ? 8314 : 7458;
    noise_freq_ = kNoise[0][0];
    dmc_freq_   = kDmc[0][0];
    // Сброс APU: регистры в ноль, включены все каналы, кроме DMC.
    for (uint8_t r = 0; r < 0x18; r++) {
        write(r, 0);
    }
    write(0x15, 0x00);
    write(0x15, 0x0f);
    fs_steps_ = 4;
    damp_     = 0;
    dac_lsb_  = 0;
    tri_freq_ = 0;
    // Фильтр FDS на 2 кГц.
    const double leak = std::exp(-2.0 * 3.14159 * 2000.0 * kFdsClocks / clock);
    fds_.rc_k         = static_cast<int32_t>(leak * 4096.0);
    fds_.rc_l         = 4096 - fds_.rc_k;
    if (has_fds_) {
        write(0x3f, 0x00);
        write(0x3f, 0x83);
        // Сброс FDS: громкость, скорость огибающих, волна и модулятор стоят.
        static constexpr uint8_t kReset[][2] = {{0x20, 0x80}, {0x2a, 0xff}, {0x22, 0x00}, {0x23, 0x80}, {0x24, 0x80},
                                                {0x25, 0x00}, {0x26, 0x00}, {0x27, 0x80}, {0x29, 0x00}};
        for (const auto& rv : kReset) {
            write(rv[0], rv[1]);
        }
    }
}

void NesApu::sweep(int32_t i) {
    Pulse& p        = sq_[i];
    int32_t shifted = p.freq >> p.sweep_shift;
    // Первый прямоугольник при уменьшении вычитает на единицу больше (обратный код), как у 2A03.
    if (i == 0 && p.sweep_neg) shifted += 1;
    p.sfreq = p.freq + (p.sweep_neg ? -shifted : shifted);
}

// Шаг кадрового счётчика: огибающие, длины, свип, линейный счётчик.
void NesApu::frame(int32_t step) {
    if (step > 3) return;
    for (Pulse& p : sq_) {
        p.env.clock();
    }
    if ((step & 1) == 0) {
        for (int32_t i = 0; i < 2; i++) {
            Pulse& p = sq_[i];
            if (!p.env.loop && p.length > 0) --p.length;
            // Делитель идёт и при выключенном свипе.
            if (--p.sweep_div <= 0) {
                if (p.sweep_on && !sweep_muted(p) && p.sweep_shift > 0) {
                    p.freq = p.sfreq < 0 ? 0 : p.sfreq;
                    sweep(i); // цель следующего шага глушит канал уже сейчас
                    if (p.counter > p.freq) p.counter = p.freq;
                }
                p.sweep_div = p.sweep_period + 1;
            }
            if (p.sweep_write) {
                p.sweep_div   = p.sweep_period + 1;
                p.sweep_write = false;
            }
        }
    }
    if (lin_halt_) {
        lin_ = lin_reload_;
    } else if (lin_ > 0) {
        --lin_;
    }
    if (!lin_control_) lin_halt_ = false;
    noise_env_.clock();
    if ((step & 1) == 0) {
        if (!lin_control_ && tri_length_ > 0) --tri_length_;
        if (!noise_env_.loop && noise_length_ > 0) --noise_length_;
    }
}

void NesApu::pulse(Pulse& p, uint32_t clocks) {
    p.counter += static_cast<int32_t>(clocks);
    if (p.counter <= p.freq) return;
    const int32_t steps  = p.counter / (p.freq + 1);
    p.phase              = (p.phase + steps) & 15;
    p.counter           -= steps * (p.freq + 1);
}

int32_t NesApu::pulse_level(const Pulse& p) {
    return audible(p) && kDuty[p.duty][p.phase] != 0 ? p.env.volume() : 0;
}

// Тактов до смены уровня звучащего прямоугольника.
uint32_t NesApu::pulse_until(const Pulse& p) {
    const int32_t steps = kDutyRuns.n[p.duty][p.phase];
    return static_cast<uint32_t>(steps * (p.freq + 1) - p.counter);
}

void NesApu::triangle(uint32_t clocks) {
    if (!tri_runs()) return;
    tri_counter_ += clocks;
    if (tri_counter_ <= tri_freq_) return;
    const uint32_t steps  = tri_counter_ / (tri_freq_ + 1u);
    tri_phase_            = static_cast<int32_t>((static_cast<uint32_t>(tri_phase_) + steps) & 31u);
    tri_counter_         -= steps * (tri_freq_ + 1u);
}

uint32_t NesApu::noise(uint32_t clocks) {
    uint32_t area = 0;
    uint32_t bit  = (noise_ >> 14) & 1u;
    while (noise_counter_ + clocks >= noise_freq_) {
        const uint32_t part  = noise_freq_ - noise_counter_;
        area                += bit * part;
        clocks              -= part;
        noise_counter_       = 0;
        const uint32_t fb    = (noise_ & 1u) ^ ((noise_ & noise_tap_) != 0 ? 1u : 0u);
        noise_               = (noise_ >> 1) | (fb << 14);
        bit                  = (noise_ >> 14) & 1u;
    }
    noise_counter_ += clocks;
    return area + bit * clocks;
}

void NesApu::dmc(uint32_t clocks) {
    dmc_counter_ += clocks;
    while (dmc_counter_ >= dmc_freq_) {
        if (dmc_data_ != kDmcShiftEmpty) {
            if ((dmc_data_ & 1u) != 0 && damp_ < 63) {
                damp_++;
            } else if ((dmc_data_ & 1u) == 0 && damp_ > 0) {
                damp_--;
            }
            dmc_data_ >>= 1;
        }
        if (dmc_data_ == kDmcShiftEmpty && dmc_active_) {
            dmc_data_  = rom_(dmc_addr_);
            dmc_data_ |= kDmcShiftLoaded;
            if (dmc_len_ > 0) {
                dmc_addr_ = ((dmc_addr_ + 1u) & 0xffffu) | 0x8000u;
                dmc_len_--;
            }
        }
        if (dmc_len_ == 0) {
            if ((dmc_mode_ & 1) != 0) {
                dmc_addr_ = (dmc_adr_reg_ << 6) | 0xc000u;
                dmc_len_  = (dmc_len_reg_ << 4) + 1u;
            } else {
                dmc_active_ = false;
            }
        }
        dmc_counter_ -= dmc_freq_;
    }
}

SOUNDSINTH_ALWAYS_INLINE int32_t NesApu::tnd_mix(uint32_t t, uint32_t n, uint32_t d) {
    const uint32_t key = (t << 16) | (n << 8) | d;
    return key == tnd_key_ ? tnd_val_ : tnd_remix(t, n, d, key);
}

SOUNDSINTH_NOINLINE int32_t NesApu::tnd_remix(uint32_t t, uint32_t n, uint32_t d, uint32_t key) {
    tnd_key_ = key;
    if ((t | n | d) == 0) return tnd_val_ = 0;
    const float x       = static_cast<float>(t) / kTndTri + static_cast<float>(n) / kTndNoise + static_cast<float>(d) / kTndDmc;
    const uint32_t volt = static_cast<uint32_t>(static_cast<float>(kTndMaster * kTndGain) / (kTndBias + 1.0f / x));
    return tnd_val_     = static_cast<int32_t>(volt) * 4;
}

// Огибающие FDS (модулятор и волна): шаг раз в (скорость + 1) * master_speed * 8 тактов.
void NesApu::fds_envelopes(uint32_t clocks) {
    Fds& f = fds_;
    if (f.env_halt || f.wav_halt || f.master_speed == 0) return;
    for (int32_t i = 0; i < 2; i++) {
        if (f.env_off[i]) continue;
        f.env_timer[i]        += clocks;
        const uint32_t period  = ((f.env_speed[i] + 1u) * f.master_speed) << 3;
        while (f.env_timer[i] >= period) {
            if (f.env_mode[i]) {
                if (f.env_out[i] < 32) ++f.env_out[i];
            } else if (f.env_out[i] > 0) {
                --f.env_out[i];
            }
            f.env_timer[i] -= period;
        }
    }
}

// Модулятор: шаги таблицы mod, пройденные за clocks, сдвигают позицию mod_pos.
void NesApu::fds_mod_run(uint32_t clocks) {
    Fds& f = fds_;
    if (f.mod_halt) return;
    const uint32_t start  = f.phase[kMod] >> 16;
    f.phase[kMod]        += clocks * f.freq[kMod];
    const uint32_t end    = f.phase[kMod] >> 16;
    f.phase[kMod]        &= 0x3fffff;
    for (uint32_t p = start; p < end; ++p) {
        const uint32_t wv = f.mod[p & 0x3fu];
        if (wv == 4) {
            f.mod_pos = 0;
        } else {
            f.mod_pos = static_cast<uint32_t>(static_cast<int32_t>(f.mod_pos) + kFdsBias[wv & 7]) & 0x7fu;
        }
    }
}

// Сдвиг частоты волны модулятором: арифметика и округление чипа FDS, как у NSFPlay.
int32_t NesApu::fds_mod_offset() const {
    const Fds& f = fds_;
    if (f.env_out[kMod] == 0) return 0;
    const int32_t pos   = f.mod_pos < 64 ? static_cast<int32_t>(f.mod_pos) : static_cast<int32_t>(f.mod_pos) - 128;
    int32_t temp        = pos * static_cast<int32_t>(f.env_out[kMod]);
    int32_t rem         = temp & 0x0fu;
    temp              >>= 4;
    if (rem > 0 && (temp & 0x80u) == 0) temp += pos < 0 ? -1 : 2;
    while (temp >= 192) {
        temp -= 256;
    }
    while (temp < -64) {
        temp += 256;
    }
    temp   = static_cast<int32_t>(f.freq[kWave]) * temp;
    rem    = temp & 0x3fu;
    temp >>= 6;
    if (rem >= 32) temp += 1;
    return temp;
}

// Отсчёт волны с громкостью огибающей, мастер-громкость и RC-фильтр выхода.
int32_t NesApu::fds_output() {
    Fds& f             = fds_;
    const uint32_t vol = f.env_out[kWave] > 32 ? 32u : f.env_out[kWave];
    if (!f.wav_write) f.out = static_cast<int32_t>(f.wave[(f.phase[kWave] >> 16) & 0x3fu] * vol);
    const int32_t v = f.out * fds_master_[f.master_vol] >> 8;
    // rc с 4 дробными разрядами: усечение Q12 без них стоит в мёртвой зоне
    // до 36 единиц и съедает тихие ноты. Предел 2930 * 16 * 4096 < 2^31.
    f.rc = (f.rc * f.rc_k + v * 16 * f.rc_l) >> 12;
    return f.rc >> 2;
}

int32_t NesApu::fds_tick(uint32_t clocks) {
    Fds& f = fds_;
    fds_envelopes(clocks);
    fds_mod_run(clocks);
    if (!f.wav_halt) {
        const int32_t fr = static_cast<int32_t>(f.freq[kWave]) + fds_mod_offset();
        f.phase[kWave]   = (f.phase[kWave] + clocks * static_cast<uint32_t>(fr)) & 0x3fffffu;
    }
    return fds_output();
}

// Среднее отсчётов FDS за clocks тактов.
int32_t NesApu::fds_mean(uint32_t clocks) {
    fds_left_        += clocks;
    const uint32_t k  = fds_left_ / kFdsClocks;
    if (k == 0) return fds_out_;
    fds_left_   -= k * kFdsClocks;
    int32_t sum  = 0;
    for (uint32_t i = 0; i < k; i++) {
        sum += fds_tick(kFdsClocks);
    }
    return sum / static_cast<int32_t>(k);
}

// Тактов до ближайшего перепада или шага кадрового счётчика, не больше limit.
SOUNDSINTH_ALWAYS_INLINE uint32_t NesApu::until(uint32_t limit) const {
    auto near = [&limit](uint32_t t) { limit = t < limit ? t : limit; };
    // Запись периода прижимает счётчик к новому периоду: шаг - на ближайшем такте.
    auto left = [](uint32_t period, uint32_t counter) { return period > counter ? period - counter : 1u; };
    near(left(static_cast<uint32_t>(fs_length_) + 1u, static_cast<uint32_t>(fs_count_)));
    for (const Pulse& p : sq_) {
        if (audible(p)) near(pulse_until(p));
    }
    if (tri_runs()) near(tri_freq_ + 1u - tri_counter_);
    if (noise_volume() != 0 && !noise_fast()) near(left(noise_freq_, noise_counter_));
    if (dmc_active_ || dmc_data_ != kDmcShiftEmpty) near(left(dmc_freq_, dmc_counter_));
    return limit;
}

// Каналы на clocks тактов, не дальше until(). Возвращает площадь шума: такты
// с единицей на громкость.
SOUNDSINTH_ALWAYS_INLINE uint32_t NesApu::run(uint32_t clocks) {
    pulse(sq_[0], clocks);
    pulse(sq_[1], clocks);
    triangle(clocks);
    // Немой шум и пустой DMC стоят: на выход идёт 0, а сдвиг раз в 4 такта
    // стоил бы 2.4% ядра.
    const auto hiss = static_cast<uint32_t>(noise_volume());
    uint32_t area   = 0;
    if (hiss != 0) area = noise(clocks) * hiss;
    if (dmc_active_ || dmc_data_ != kDmcShiftEmpty) dmc(clocks);
    fs_count_ += static_cast<int32_t>(clocks);
    if (fs_count_ > fs_length_) {
        frame(fs_step_);
        fs_count_ -= fs_length_;
        if (++fs_step_ >= fs_steps_) fs_step_ = 0;
    }
    return area;
}

// Сумма каналов сейчас.
SOUNDSINTH_ALWAYS_INLINE int32_t NesApu::level() {
    uint32_t nz = noise_mean_;
    if (!noise_fast()) nz = (noise_ & 0x4000u) != 0 ? static_cast<uint32_t>(noise_volume()) * 16u : 0u;
    return pulse_mix_[pulse_level(sq_[0])][pulse_level(sq_[1])] + tnd_mix(kTri[tri_phase_], nz, static_cast<uint32_t>((damp_ << 1) + dac_lsb_)) + fds_out_;
}

bool NesApu::render(Row* row, int16_t* out, uint32_t n) {
    uint64_t t          = out_.begin(n, row);
    const uint64_t stop = out_.last() + 1u;
    out_.put(out_.at(t), 0, level());
    for (uint32_t i = 0; t < stop;) {
        // Отсчёт выхода целиком нужен только средним: быстрому шуму и FDS.
        const bool mean     = has_fds_ || noise_fast();
        const uint64_t end  = mean && i + 1u < n ? out_.first(i + 1u) : stop;
        const uint64_t from = t;
        uint32_t area       = 0;
        while (t < end) {
            const uint32_t step  = until(static_cast<uint32_t>(end - t));
            area                += run(step);
            t                   += step;
            out_.put(out_.at(t), 0, level());
            if (!mean && noise_fast()) break;
        }
        if (mean) {
            const auto clocks = static_cast<uint32_t>(end - from);
            noise_mean_       = (area * 16u + clocks / 2u) / clocks;
            if (has_fds_) fds_out_ = fds_mean(clocks);
            out_.put_flat(i, 0, level());
            i++;
        } else {
            i = t < stop ? out_.at(t).idx : n;
        }
    }
    int16_t* const to[1] = {out};
    return out_.end(to);
}

void NesApu::fds_write(uint32_t adr, uint8_t data) {
    Fds& f = fds_;
    if (adr == 0x4023) {
        f.io = (data & 2u) != 0;
        return;
    }
    if (!f.io || adr < 0x4040 || adr > 0x408a) return;
    if (adr < 0x4080) {
        if (f.wav_write) f.wave[adr - 0x4040] = data & 0x3fu;
        return;
    }
    switch (adr & 0xffu) {
        case 0x80:
        case 0x84: {
            const int32_t i = (adr & 0xffu) == 0x80 ? 1 : 0;
            f.env_off[i]    = (data & 0x80u) != 0;
            f.env_mode[i]   = (data & 0x40u) != 0;
            f.env_timer[i]  = 0;
            f.env_speed[i]  = data & 0x3fu;
            if (f.env_off[i]) f.env_out[i] = f.env_speed[i];
            break;
        }
        case 0x82:
            f.freq[kWave] = (f.freq[kWave] & 0xf00u) | data;
            break;
        case 0x83:
            f.freq[kWave] = (f.freq[kWave] & 0xffu) | ((data & 0x0fu) << 8);
            f.wav_halt    = (data & 0x80u) != 0;
            f.env_halt    = (data & 0x40u) != 0;
            if (f.wav_halt) f.phase[kWave] = 0;
            if (f.env_halt) f.env_timer[kMod] = f.env_timer[kWave] = 0;
            break;
        case 0x85:
            f.mod_pos = data & 0x7fu;
            break;
        case 0x86:
            f.freq[kMod] = (f.freq[kMod] & 0xf00u) | data;
            break;
        case 0x87:
            f.freq[kMod] = (f.freq[kMod] & 0xffu) | ((data & 0x0fu) << 8);
            f.mod_halt   = (data & 0x80u) != 0;
            if (f.mod_halt) f.phase[kMod] &= 0x3f0000;
            break;
        case 0x88:
            if (f.mod_halt) {
                for (int32_t k = 0; k < 2; k++) {
                    f.mod[(f.phase[kMod] >> 16) & 0x3fu] = data & 0x7fu;
                    f.phase[kMod]                        = (f.phase[kMod] + 0x10000u) & 0x3fffffu;
                }
            }
            break;
        case 0x89:
            f.wav_write  = (data & 0x80u) != 0;
            f.master_vol = data & 3u;
            break;
        case 0x8a:
            f.master_speed    = data;
            f.env_timer[kMod] = f.env_timer[kWave] = 0;
            break;
        default:
            break;
    }
}

void NesApu::write(uint8_t reg, uint8_t data) {
    if (reg >= 0x40) {
        if (has_fds_) fds_write(0x4000u | reg, data);
        return;
    }
    if (reg >= 0x20) {
        if (has_fds_) fds_write(reg == 0x3f ? 0x4023u : 0x4080u | (reg & 0x1fu), data);
        return;
    }
    if (reg < 8) {
        const int32_t ch = reg >> 2;
        Pulse& p         = sq_[ch];
        switch (reg & 3) {
            case 0: // SQx_VOL
                p.env.load(data);
                p.duty = (data >> 6) & 3;
                break;
            case 1: // SQx_SWEEP
                p.sweep_on     = ((data >> 7) & 1) != 0;
                p.sweep_period = (data >> 4) & 7;
                p.sweep_neg    = ((data >> 3) & 1) != 0;
                p.sweep_shift  = data & 7;
                p.sweep_write  = true;
                sweep(ch);
                break;
            case 2: // SQx_LO
                p.freq = data | (p.freq & 0x700u);
                sweep(ch);
                if (p.counter > p.freq) p.counter = p.freq;
                break;
            default:
                p.freq        = (p.freq & 0xffu) | ((data & 7) << 8);
                p.phase       = 0;
                p.env.restart = true;
                if (p.enable) p.length = kNesLength[(data >> 3) & 0x1fu];
                sweep(ch);
                if (p.counter > p.freq) p.counter = p.freq;
                break;
        }
        return;
    }
    switch (reg) {
        case 0x08: // TRI_LINEAR
            lin_control_ = ((data >> 7) & 1) != 0;
            lin_reload_  = data & 0x7fu;
            break;
        case 0x0a: // TRI_LO
            tri_freq_ = data | (tri_freq_ & 0x700u);
            if (tri_counter_ > tri_freq_) tri_counter_ = tri_freq_;
            break;
        case 0x0b: // TRI_HI
            tri_freq_ = (tri_freq_ & 0xffu) | ((data & 7u) << 8);
            if (tri_counter_ > tri_freq_) tri_counter_ = tri_freq_;
            lin_halt_ = true;
            if (enable_[0]) tri_length_ = kNesLength[(data >> 3) & 0x1fu];
            break;
        case 0x0c: // NOISE_VOL
            noise_env_.load(data);
            break;
        case 0x0e: // NOISE_LO
            noise_tap_  = (data & 0x80u) != 0 ? (1u << 6) : (1u << 1);
            noise_freq_ = kNoise[pal_ ? 1 : 0][data & 15];
            if (noise_counter_ > noise_freq_) noise_counter_ = noise_freq_;
            break;
        case 0x0f: // NOISE_HI
            if (enable_[1]) noise_length_ = kNesLength[(data >> 3) & 0x1fu];
            noise_env_.restart = true;
            break;
        case 0x10: // DMC_FREQ
            dmc_mode_ = (data >> 6) & 3;
            dmc_freq_ = kDmc[pal_ ? 1 : 0][data & 15];
            if (dmc_counter_ > dmc_freq_) dmc_counter_ = dmc_freq_;
            break;
        case 0x11: // DMC_RAW
            damp_    = (data >> 1) & 0x3fu;
            dac_lsb_ = data & 1;
            break;
        case 0x12: // DMC_START
            dmc_adr_reg_ = data;
            break;
        case 0x13: // DMC_LEN
            dmc_len_reg_ = data;
            break;
        case 0x15: // SND_CHN
            for (int32_t i = 0; i < 2; i++) {
                sq_[i].enable = (data & (1u << i)) != 0;
                if (!sq_[i].enable) sq_[i].length = 0;
            }
            enable_[0] = (data & 4u) != 0;
            enable_[1] = (data & 8u) != 0;
            if (!enable_[0]) tri_length_ = 0;
            if (!enable_[1]) noise_length_ = 0;
            if ((data & 16u) != 0 && !dmc_active_) {
                dmc_active_ = true;
                dmc_addr_   = 0xc000u | (dmc_adr_reg_ << 6);
                dmc_len_    = (dmc_len_reg_ << 4) + 1u;
            } else if ((data & 16u) == 0) {
                dmc_active_ = false;
            }
            break;
        case 0x17:
            fs_count_ = 0;
            if ((data & 0x80u) != 0) {
                fs_steps_ = 5;
                fs_step_  = 0;
                frame(fs_step_);
                ++fs_step_;
            } else {
                fs_steps_ = 4;
                fs_step_  = 1;
            }
            break;
        default:
            break;
    }
}

uint32_t NesApu::heard() const {
    uint32_t n = 0;
    for (const Pulse& p : sq_) {
        n += p.length > 0 && p.freq >= 8 && p.env.volume() != 0 ? 1u : 0u;
    }
    n += lin_ > 0 && tri_length_ > 0 && tri_freq_ > 0 ? 1u : 0u;
    n += noise_length_ > 0 && noise_env_.volume() != 0 ? 1u : 0u;
    n += dmc_active_ ? 1u : 0u;
    n += has_fds_ && !fds_.wav_halt && fds_.env_out[kWave] != 0 ? 1u : 0u;
    return n;
}

} // namespace soundsinth::chips
