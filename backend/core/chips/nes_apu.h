// SPDX-License-Identifier: MIT
#pragma once

// Звук NES (2A03): два прямоугольника, треугольник, шум, DMC; по желанию -
// FDS (волна 64 отсчёта с модулятором). Поведение - как у ядра NSFPlay,
// которым играет VGMPlay: таблицы нелинейного смесителя, фильтр FDS на 2 кГц.
// Выход - на частоте выхода: перепады прямоугольников, треугольника, DMC и
// медленного шума - ступеньками BLEP в своём такте, быстрый шум - средним за
// отсчёт, FDS - средним своих отсчётов на частоте вход / 4.
//
// Регистры - как их пишет журнал VGM: 0x00-0x17 - 0x4000-0x4017 APU,
// 0x20-0x3E - 0x4080-0x409E FDS, 0x3F - 0x4023 FDS, 0x40-0x7F - волна FDS
// (0x4040-0x407F). Память DMC (0x8000-0xFFFF) читает read.

#include <cstdint>

#include "core/chips/blep.h"
#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

class NesApu {
public:
    static constexpr uint32_t kMaxBatch = 64;
    using Row                           = BlepOut<1, kMaxBatch>::Row;

    // clock - вход, Гц; fds - есть ли FDS; rom - байт памяти DMC по адресу
    // 0x8000-0xFFFF; rate - частота выхода, Гц.
    void init(uint32_t clock, bool fds, RomRead rom, uint32_t rate);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов выхода в шкале int16 (сумма каналов / 2); row - строка
    // разностей на время вызова. false - тишина.
    bool render(Row* row, int16_t* out, uint32_t n);
    // Каналов со звуком, для телеметрии.
    uint32_t heard() const;

private:
    // Огибающая громкости прямоугольника и шума: param (val & 15) - и период
    // делителя, и постоянная громкость; loop - ещё и останов счётчика длины.
    struct Envelope {
        bool constant = false, loop = false, restart = false;
        int32_t param = 0, div = 0, level = 0;
        void load(uint8_t data) {
            param    = data & 15;
            constant = ((data >> 4) & 1) != 0;
            loop     = ((data >> 5) & 1) != 0;
        }
        // Такт четверти кадра: перезапуск после записи длины, иначе делитель.
        void clock() {
            if (restart) {
                restart = false;
                level   = 15;
                div     = 0;
            } else if (++div > param) {
                div = 0;
                if (loop && level == 0) {
                    level = 15;
                } else if (level > 0) {
                    --level;
                }
            }
        }
        int32_t volume() const { return constant ? param : level; }
    };
    struct Pulse {
        int32_t counter = 0, phase = 0, duty = 0, freq = 0, sfreq = 0;
        bool sweep_on = false, sweep_neg = false, sweep_write = false;
        int32_t sweep_period = 0, sweep_div = 1, sweep_shift = 0;
        Envelope env;
        int32_t length = 0;
        bool enable    = false;
    };
    // Свип глушит канал: период меньше 8 или цель свипа за 0x7FF.
    static bool sweep_muted(const Pulse& p) { return p.freq < 8 || p.sfreq >= 0x800; }
    static bool audible(const Pulse& p) { return p.length > 0 && !sweep_muted(p) && p.env.volume() != 0; }
    // Период 1 (тон 28 кГц) драйверы ставят, чтобы заглушить треугольник: у
    // приставки он не слышен, фаза стоит (как blargg, Mesen); период 0 - так же.
    bool tri_runs() const { return lin_ > 0 && tri_length_ > 0 && tri_freq_ > 1; }
    int32_t noise_volume() const { return noise_length_ > 0 ? noise_env_.volume() : 0; }
    // Шум чаще этого периода (тактов) - средним за отсчёт выхода.
    static constexpr uint32_t kFastNoise = 32;
    bool noise_fast() const { return noise_freq_ < kFastNoise && noise_volume() != 0; }
    // Пары полей FDS: модулятор и волна.
    enum : uint32_t { kMod = 0, kWave = 1 };
    struct Fds {
        bool io = true, wav_write = false, wav_halt = true, env_halt = true, mod_halt = true;
        uint8_t master_vol = 0;
        uint8_t wave[64]   = {};
        uint8_t mod[64]    = {};
        uint32_t freq[2] = {}, phase[2] = {};
        uint32_t mod_pos = 0;
        bool env_mode[2] = {}, env_off[2] = {true, true};
        uint32_t env_timer[2] = {}, env_speed[2] = {}, env_out[2] = {};
        uint32_t master_speed = 0xff;
        int32_t out = 0, rc = 0, rc_k = 0, rc_l = 0;
    };

    void make_tables();
    void sweep(int32_t i);
    void frame(int32_t step);
    // Каналы на clocks тактов.
    static void pulse(Pulse& p, uint32_t clocks);
    static int32_t pulse_level(const Pulse& p);
    static uint32_t pulse_until(const Pulse& p);
    void triangle(uint32_t clocks);
    uint32_t noise(uint32_t clocks); // тактов с единицей на выходе регистра
    void dmc(uint32_t clocks);
    uint32_t until(uint32_t limit) const;
    uint32_t run(uint32_t clocks);
    int32_t level();
    int32_t fds_tick(uint32_t clocks);
    int32_t fds_mean(uint32_t clocks);
    void fds_envelopes(uint32_t clocks);
    void fds_mod_run(uint32_t clocks);
    int32_t fds_mod_offset() const;
    int32_t fds_output();
    void fds_write(uint32_t adr, uint8_t data);
    int32_t tnd_mix(uint32_t t, uint32_t n, uint32_t d);
    int32_t tnd_remix(uint32_t t, uint32_t n, uint32_t d, uint32_t key);

    // Таблицы чипа считает init(): они лежат в объекте, то есть в арене трека.
    int16_t pulse_mix_[16][16] = {};
    int32_t fds_master_[4]     = {};
    Pulse sq_[2];
    // Треугольник, шум, DMC.
    uint32_t tri_counter_ = 0;
    uint32_t tri_freq_    = 0;
    int32_t tri_phase_    = 0;
    int32_t lin_          = 0;
    int32_t lin_reload_   = 0;
    bool lin_halt_        = false;
    bool lin_control_     = false;
    int32_t tri_length_   = 0;
    // noise_ = 1 | 41 - как у эталона VGMPlay: шум стартует с 1 | rand(), а первый
    // rand() MSVC без srand - 41.
    uint32_t noise_counter_ = 0;
    uint32_t noise_freq_    = 4;
    uint32_t noise_         = 1 | 41;
    uint32_t noise_tap_     = 2;
    int32_t noise_length_   = 0;
    Envelope noise_env_;
    bool enable_[2]       = {}; // треугольник, шум; у DMC - dmc_active_
    uint32_t dmc_counter_ = 0;
    uint32_t dmc_freq_    = 428;
    uint32_t dmc_addr_    = 0;
    uint32_t dmc_len_     = 0;
    uint32_t dmc_data_    = 0x100;
    uint32_t dmc_adr_reg_ = 0;
    uint32_t dmc_len_reg_ = 0;
    int32_t damp_         = 0;
    int32_t dac_lsb_      = 0;
    int32_t dmc_mode_     = 0;
    bool dmc_active_      = false;
    bool pal_             = false;
    // Кадровый счётчик.
    int32_t fs_count_    = 0;
    int32_t fs_length_   = 7458;
    int32_t fs_step_     = 0;
    int32_t fs_steps_    = 4;
    uint32_t noise_mean_ = 0; // быстрый шум: среднее прошлого отсчёта, 1/16
    int32_t fds_out_     = 0; // FDS: среднее прошлого отсчёта
    uint32_t fds_left_   = 0; // тактов до целого отсчёта FDS
    // Последние уровни треугольника, шума (1/16) и DMC с их смесью.
    uint32_t tnd_key_ = 0xffffffffu;
    int32_t tnd_val_  = 0;
    bool has_fds_     = false;
    Fds fds_;
    RomRead rom_;
    BlepOut<1, kMaxBatch> out_;
};

} // namespace soundsinth::chips
