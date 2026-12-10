// SPDX-License-Identifier: MIT
#include "core/chips/nes_apu.h"

#include <cmath>
#include <cstring>

namespace soundsinth::chips {

namespace {

constexpr uint8_t kLength[32]    = {0x0A, 0xFE, 0x14, 0x02, 0x28, 0x04, 0x50, 0x06, 0xA0, 0x08, 0x3C, 0x0A, 0x0E, 0x0C, 0x1A, 0x0E,
                                    0x0C, 0x10, 0x18, 0x12, 0x30, 0x14, 0x60, 0x16, 0xC0, 0x18, 0x48, 0x1A, 0x10, 0x1C, 0x20, 0x1E};
constexpr uint8_t kDuty[4][16]   = {{0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                    {0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                    {0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0},
                                    {1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}};
constexpr uint8_t kTri[32]       = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
constexpr uint16_t kNoise[2][16] = {{4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068},
                                    {4, 8, 14, 30, 60, 88, 118, 148, 188, 236, 354, 472, 708, 944, 1890, 3778}};
constexpr uint16_t kDmc[2][16]   = {{428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54},
                                    {398, 354, 316, 298, 276, 236, 210, 198, 176, 148, 132, 118, 98, 78, 66, 50}};
constexpr int32_t kFdsBias[8]    = {0, 1, 2, 4, 0, -4, -2, -1};

// Смесители NSFPlay. Прямоугольники: сумма двух каналов по нелинейной
// таблице, делённая между ними пропорционально. Треугольник, шум и DMC -
// своя нелинейная формула; доли каналов - линейные веса 3:2:1.
constexpr double kTndMaster = 8192.0 * 0.75;

} // namespace

void NesApu::make_tables() {
    int32_t sq[32] = {};
    for (int i = 1; i < 32; i++) {
        sq[i] = static_cast<int32_t>((8192.0 * 95.88) / (8128.0 / i + 100));
    }
    for (int a = 0; a < 16; a++) {
        for (int b = 0; b < 16; b++) {
            const int32_t v = sq[a + b], ref = (a + b) << 6;
            const int32_t m  = ref > 0 ? ((a << 6) * v) / ref + ((b << 6) * v) / ref : 2 * v;
            pulse_mix_[a][b] = static_cast<int16_t>(m * 4);
        }
    }
    for (int i = 0; i < 16; i++) {
        lin_t_[i] = static_cast<uint16_t>(kTndMaster * (3.0 * i) / 208.0);
        lin_n_[i] = static_cast<uint16_t>(kTndMaster * (2.0 * i) / 208.0);
    }
    for (int i = 0; i < 128; i++) {
        lin_d_[i] = static_cast<uint16_t>(kTndMaster * i / 208.0);
    }
    const double vol = 2.4 * 1223.0, max_out = 32.0 * 63.0;
    for (int i = 0; i < 4; i++) {
        fds_master_[i] = static_cast<int32_t>((vol / max_out) * 256.0 * 2.0 / (i + 2));
    }
}

void NesApu::init(uint32_t clock, bool fds, ReadFn read, void* ctx) {
    *this = NesApu{};
    make_tables();
    read_    = read;
    ctx_     = ctx;
    has_fds_ = fds;
    pal_     = (clock > 1662607u ? clock - 1662607u : 1662607u - clock) <= 1000u;
    // Отсчёт - вход / 4; время в тактах чипа, Q24, как у NSFPlay.
    const uint32_t rate = clock / 4u;
    tick_step_          = static_cast<uint32_t>(16777216.0 * clock / rate + 0.5);
    fs_length_          = pal_ ? 8314 : 7458;
    noise_freq_         = kNoise[0][0];
    dmc_freq_           = kDmc[0][0];
    // Сброс APU: регистры в ноль, включены все каналы, кроме DMC.
    for (uint8_t r = 0; r < 8; r++) {
        write(r, 0);
    }
    for (uint8_t r = 8; r < 0x18; r++) {
        write(r, 0);
    }
    write(0x15, 0x00);
    write(0x15, 0x0f);
    fs_steps_ = 4;
    damp_     = 0;
    dac_lsb_  = 0;
    tri_freq_ = 0;
    // Фильтр FDS на 2 кГц.
    const double leak = std::exp(-2.0 * 3.14159 * 2000.0 / rate);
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

void NesApu::sweep(int i) {
    Pulse& p        = sq_[i];
    int32_t shifted = p.freq >> p.sweep_shift;
    // Первый прямоугольник при уменьшении вычитает на единицу больше (обратный код), как у 2A03.
    if (i == 0 && p.sweep_neg) shifted += 1;
    p.sfreq = p.freq + (p.sweep_neg ? -shifted : shifted);
}

// Шаг кадрового счётчика: огибающие, длины, свип, линейный счётчик.
void NesApu::frame(int s) {
    if (s > 3) return;
    for (int i = 0; i < 2; i++) {
        Pulse& p     = sq_[i];
        bool divider = false;
        if (p.env_write) {
            p.env_write = false;
            p.env       = 15;
            p.env_div   = 0;
        } else if (++p.env_div > p.env_period) {
            divider   = true;
            p.env_div = 0;
        }
        if (divider) {
            if (p.env_loop && p.env == 0) {
                p.env = 15;
            } else if (p.env > 0) {
                --p.env;
            }
        }
    }
    if ((s & 1) == 0) {
        for (int i = 0; i < 2; i++) {
            Pulse& p = sq_[i];
            if (!p.env_loop && p.length > 0) --p.length;
            if (!p.sweep_on) continue;
            if (--p.sweep_div <= 0) {
                sweep(i);
                if (p.freq >= 8 && p.sfreq < 0x800 && p.sweep_shift > 0) {
                    p.freq = p.sfreq < 0 ? 0 : p.sfreq;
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
    bool divider = false;
    if (lin_halt_) {
        lin_ = lin_reload_;
    } else if (lin_ > 0) {
        --lin_;
    }
    if (!lin_control_) lin_halt_ = false;
    if (nenv_write_) {
        nenv_write_ = false;
        nenv_       = 15;
        nenv_div_   = 0;
    } else if (++nenv_div_ > nenv_period_) {
        divider   = true;
        nenv_div_ = 0;
    }
    if (divider) {
        if (nenv_loop_ && nenv_ == 0) {
            nenv_ = 15;
        } else if (nenv_ > 0) {
            --nenv_;
        }
    }
    if ((s & 1) == 0) {
        if (!lin_control_ && tri_length_ > 0) --tri_length_;
        if (!nenv_loop_ && noise_length_ > 0) --noise_length_;
    }
}

int32_t NesApu::pulse(int i, uint32_t clocks) {
    Pulse& p   = sq_[i];
    p.counter += static_cast<int32_t>(clocks);
    while (p.counter > p.freq) {
        p.phase    = (p.phase + 1) & 15;
        p.counter -= p.freq + 1;
    }
    if (p.length > 0 && p.freq >= 8 && p.sfreq < 0x800) {
        const int32_t v = p.env_off ? p.volume : p.env;
        return kDuty[p.duty][p.phase] != 0 ? v : 0;
    }
    return 0;
}

uint32_t NesApu::triangle(uint32_t clocks) {
    if (lin_ > 0 && tri_length_ > 0 && tri_freq_ > 0) {
        tri_counter_ += clocks;
        while (tri_counter_ > tri_freq_) {
            tri_phase_    = (tri_phase_ + 1) & 31;
            tri_counter_ -= tri_freq_ + 1;
        }
    }
    return kTri[tri_phase_];
}

// Шум: смена значения внутри отсчёта сглаживается средним по времени.
uint32_t NesApu::noise(uint32_t clocks) {
    uint32_t env = nenv_off_ ? static_cast<uint32_t>(noise_volume_) : static_cast<uint32_t>(nenv_);
    if (noise_length_ < 1) env = 0;
    uint32_t last = (noise_ & 0x4000u) != 0 ? env : 0;
    if (clocks < 1) return last;
    uint32_t count = 0, accum = 0;
    noise_counter_ += clocks;
    while (noise_counter_ >= noise_freq_) {
        const uint32_t fb = (noise_ & 1u) ^ ((noise_ & noise_tap_) != 0 ? 1u : 0u);
        noise_            = (noise_ >> 1) | (fb << 14);
        ++count;
        accum          += last;
        last            = (noise_ & 0x4000u) != 0 ? env : 0;
        noise_counter_ -= noise_freq_;
    }
    if (count < 1) return last;
    const uint32_t before = clocks - noise_counter_;
    accum                 = accum * before + last * noise_counter_ * count;
    return accum / (clocks * count);
}

uint32_t NesApu::dmc(uint32_t clocks) {
    dmc_counter_ += clocks;
    while (dmc_counter_ >= dmc_freq_) {
        if (dmc_data_ != 0x100) {
            if ((dmc_data_ & 1u) != 0 && damp_ < 63) {
                damp_++;
            } else if ((dmc_data_ & 1u) == 0 && damp_ > 0) {
                damp_--;
            }
            dmc_data_ >>= 1;
        }
        if (dmc_data_ == 0x100 && dmc_active_) {
            dmc_data_  = read_(ctx_, dmc_addr_);
            dmc_data_ |= 0x10000u;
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
    return static_cast<uint32_t>((damp_ << 1) + dac_lsb_);
}

int32_t NesApu::tnd_mix(uint32_t t, uint32_t n, uint32_t d) {
    const uint32_t key = (t << 16) | (n << 8) | d;
    if (key == tnd_key_) return tnd_val_;
    tnd_key_           = key;
    const uint32_t ref = lin_t_[t] + lin_n_[n] + lin_d_[d];
    if (ref == 0) return tnd_val_ = 0;
    const float x       = static_cast<float>(t) / 8227.0f + static_cast<float>(n) / 12241.0f + static_cast<float>(d) / 22638.0f;
    const uint32_t volt = static_cast<uint32_t>(static_cast<float>(kTndMaster * 159.79) / (100.0f + 1.0f / x));
    const int32_t m0 = static_cast<int32_t>(lin_t_[t] * volt / ref), m1 = static_cast<int32_t>(lin_n_[n] * volt / ref);
    const int32_t m2 = static_cast<int32_t>(lin_d_[d] * volt / ref);
    // DMC у NSFPlay со знаком минус.
    return tnd_val_ = (m0 + m1 - m2) * 4;
}

int32_t NesApu::fds_tick(uint32_t clocks) {
    Fds& f = fds_;
    if (!f.env_halt && !f.wav_halt && f.master_speed != 0) {
        for (int i = 0; i < 2; i++) {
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
    if (!f.mod_halt) {
        const uint32_t start  = f.phase[0] >> 16;
        f.phase[0]           += clocks * f.freq[0];
        const uint32_t end    = f.phase[0] >> 16;
        f.phase[0]           &= 0x3fffff;
        for (uint32_t p = start; p < end; ++p) {
            const uint32_t wv = f.mod[p & 0x3f];
            if (wv == 4) {
                f.mod_pos = 0;
            } else {
                f.mod_pos = static_cast<uint32_t>(static_cast<int32_t>(f.mod_pos) + kFdsBias[wv & 7]) & 0x7f;
            }
        }
    }
    if (!f.wav_halt) {
        // Сдвиг частоты волны модулятором: арифметика и округление чипа FDS, как у NSFPlay.
        int32_t mod = 0;
        if (f.env_out[0] != 0) {
            const int32_t pos   = f.mod_pos < 64 ? static_cast<int32_t>(f.mod_pos) : static_cast<int32_t>(f.mod_pos) - 128;
            int32_t temp        = pos * static_cast<int32_t>(f.env_out[0]);
            int32_t rem         = temp & 0x0f;
            temp              >>= 4;
            if (rem > 0 && (temp & 0x80) == 0) temp += pos < 0 ? -1 : 2;
            while (temp >= 192) {
                temp -= 256;
            }
            while (temp < -64) {
                temp += 256;
            }
            temp   = static_cast<int32_t>(f.freq[1]) * temp;
            rem    = temp & 0x3f;
            temp >>= 6;
            if (rem >= 32) temp += 1;
            mod = temp;
        }
        const int32_t fr = static_cast<int32_t>(f.freq[1]) + mod;
        f.phase[1]       = (f.phase[1] + clocks * static_cast<uint32_t>(fr)) & 0x3fffff;
    }
    const uint32_t vol = f.env_out[1] > 32 ? 32u : f.env_out[1];
    if (!f.wav_write) f.out = static_cast<int32_t>(f.wave[(f.phase[1] >> 16) & 0x3f] * vol);
    const int32_t v = f.out * fds_master_[f.master_vol] >> 8;
    f.rc            = (f.rc * f.rc_k + v * f.rc_l) >> 12;
    return f.rc * 4;
}

void NesApu::generate(int16_t* out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        tick_                 += tick_step_;
        const uint32_t clocks  = ((tick_ >> 24) - tick_last_) & 0xffu;
        tick_last_             = tick_ >> 24;
        const int32_t sq       = pulse_mix_[pulse(0, clocks)][pulse(1, clocks)];
        // Кадровый счётчик - после прямоугольников, до треугольника, шума и DMC, как у NSFPlay.
        fs_count_ += static_cast<int32_t>(clocks);
        while (fs_count_ > fs_length_) {
            frame(fs_step_);
            fs_count_ -= fs_length_;
            if (++fs_step_ >= fs_steps_) fs_step_ = 0;
        }
        const uint32_t t = triangle(clocks), nz = noise(clocks), d = dmc(clocks);
        int32_t s = sq + tnd_mix(t, nz, d);
        if (has_fds_) s += fds_tick(clocks);
        s      >>= 1;
        out[i]   = static_cast<int16_t>(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
    }
}

void NesApu::fds_write(uint32_t adr, uint8_t val) {
    Fds& f = fds_;
    if (adr == 0x4023) {
        f.io = (val & 2u) != 0;
        return;
    }
    if (!f.io || adr < 0x4040 || adr > 0x408a) return;
    if (adr < 0x4080) {
        if (f.wav_write) f.wave[adr - 0x4040] = val & 0x3f;
        return;
    }
    switch (adr & 0xff) {
        case 0x80:
        case 0x84: {
            const int i    = (adr & 0xff) == 0x80 ? 1 : 0;
            f.env_off[i]   = (val & 0x80u) != 0;
            f.env_mode[i]  = (val & 0x40u) != 0;
            f.env_timer[i] = 0;
            f.env_speed[i] = val & 0x3fu;
            if (f.env_off[i]) f.env_out[i] = f.env_speed[i];
            break;
        }
        case 0x82:
            f.freq[1] = (f.freq[1] & 0xf00u) | val;
            break;
        case 0x83:
            f.freq[1]  = (f.freq[1] & 0xffu) | ((val & 0x0fu) << 8);
            f.wav_halt = (val & 0x80u) != 0;
            f.env_halt = (val & 0x40u) != 0;
            if (f.wav_halt) f.phase[1] = 0;
            if (f.env_halt) f.env_timer[0] = f.env_timer[1] = 0;
            break;
        case 0x85:
            f.mod_pos = val & 0x7fu;
            break;
        case 0x86:
            f.freq[0] = (f.freq[0] & 0xf00u) | val;
            break;
        case 0x87:
            f.freq[0]  = (f.freq[0] & 0xffu) | ((val & 0x0fu) << 8);
            f.mod_halt = (val & 0x80u) != 0;
            if (f.mod_halt) f.phase[0] &= 0x3f0000;
            break;
        case 0x88:
            if (f.mod_halt) {
                for (int k = 0; k < 2; k++) {
                    f.mod[(f.phase[0] >> 16) & 0x3f] = val & 0x7fu;
                    f.phase[0]                       = (f.phase[0] + 0x10000u) & 0x3fffff;
                }
            }
            break;
        case 0x89:
            f.wav_write  = (val & 0x80u) != 0;
            f.master_vol = val & 3u;
            break;
        case 0x8a:
            f.master_speed = val;
            f.env_timer[0] = f.env_timer[1] = 0;
            break;
        default:
            break;
    }
}

void NesApu::write(uint8_t reg, uint8_t val) {
    if (reg >= 0x40) {
        if (has_fds_) fds_write(0x4000u | reg, val);
        return;
    }
    if (reg >= 0x20) {
        if (has_fds_) fds_write(reg == 0x3f ? 0x4023u : 0x4080u | (reg & 0x1fu), val);
        return;
    }
    if (reg < 8) {
        const int ch = reg >> 2;
        Pulse& p     = sq_[ch];
        switch (reg & 3) {
            case 0:
                p.volume     = val & 15;
                p.env_off    = ((val >> 4) & 1) != 0;
                p.env_loop   = ((val >> 5) & 1) != 0;
                p.env_period = val & 15;
                p.duty       = (val >> 6) & 3;
                break;
            case 1:
                p.sweep_on     = ((val >> 7) & 1) != 0;
                p.sweep_period = (val >> 4) & 7;
                p.sweep_neg    = ((val >> 3) & 1) != 0;
                p.sweep_shift  = val & 7;
                p.sweep_write  = true;
                sweep(ch);
                break;
            case 2:
                p.freq = val | (p.freq & 0x700);
                sweep(ch);
                if (p.counter > p.freq) p.counter = p.freq;
                break;
            default:
                p.freq      = (p.freq & 0xff) | ((val & 7) << 8);
                p.phase     = 0;
                p.env_write = true;
                if (p.enable) p.length = kLength[(val >> 3) & 0x1f];
                sweep(ch);
                if (p.counter > p.freq) p.counter = p.freq;
                break;
        }
        return;
    }
    switch (reg) {
        case 0x08:
            lin_control_ = ((val >> 7) & 1) != 0;
            lin_reload_  = val & 0x7f;
            break;
        case 0x0a:
            tri_freq_ = val | (tri_freq_ & 0x700u);
            if (tri_counter_ > tri_freq_) tri_counter_ = tri_freq_;
            break;
        case 0x0b:
            tri_freq_ = (tri_freq_ & 0xffu) | ((val & 7u) << 8);
            if (tri_counter_ > tri_freq_) tri_counter_ = tri_freq_;
            lin_halt_ = true;
            if (enable_[0]) tri_length_ = kLength[(val >> 3) & 0x1f];
            break;
        case 0x0c:
            noise_volume_ = val & 15;
            nenv_period_  = val & 15;
            nenv_off_     = ((val >> 4) & 1) != 0;
            nenv_loop_    = ((val >> 5) & 1) != 0;
            break;
        case 0x0e:
            noise_tap_  = (val & 0x80u) != 0 ? (1u << 6) : (1u << 1);
            noise_freq_ = kNoise[pal_ ? 1 : 0][val & 15];
            if (noise_counter_ > noise_freq_) noise_counter_ = noise_freq_;
            break;
        case 0x0f:
            if (enable_[1]) noise_length_ = kLength[(val >> 3) & 0x1f];
            nenv_write_ = true;
            break;
        case 0x10:
            dmc_mode_ = (val >> 6) & 3;
            dmc_freq_ = kDmc[pal_ ? 1 : 0][val & 15];
            if (dmc_counter_ > dmc_freq_) dmc_counter_ = dmc_freq_;
            break;
        case 0x11:
            damp_    = (val >> 1) & 0x3f;
            dac_lsb_ = val & 1;
            break;
        case 0x12:
            dmc_adr_reg_ = val;
            break;
        case 0x13:
            dmc_len_reg_ = val;
            break;
        case 0x15:
            for (int i = 0; i < 2; i++) {
                sq_[i].enable = (val & (1u << i)) != 0;
                if (!sq_[i].enable) sq_[i].length = 0;
            }
            enable_[0] = (val & 4u) != 0;
            enable_[1] = (val & 8u) != 0;
            if (!enable_[0]) tri_length_ = 0;
            if (!enable_[1]) noise_length_ = 0;
            if ((val & 16u) != 0 && !dmc_active_) {
                enable_[2] = dmc_active_ = true;
                dmc_addr_                = 0xc000u | (dmc_adr_reg_ << 6);
                dmc_len_                 = (dmc_len_reg_ << 4) + 1u;
            } else if ((val & 16u) == 0) {
                enable_[2] = dmc_active_ = false;
            }
            break;
        case 0x17:
            fs_count_ = 0;
            if ((val & 0x80u) != 0) {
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
        n += p.length > 0 && p.freq >= 8 && (p.env_off ? p.volume : p.env) != 0 ? 1u : 0u;
    }
    n += lin_ > 0 && tri_length_ > 0 && tri_freq_ > 0 ? 1u : 0u;
    n += noise_length_ > 0 && (nenv_off_ ? noise_volume_ : nenv_) != 0 ? 1u : 0u;
    n += dmc_active_ ? 1u : 0u;
    n += has_fds_ && !fds_.wav_halt && fds_.env_out[1] != 0 ? 1u : 0u;
    return n;
}

} // namespace soundsinth::chips
