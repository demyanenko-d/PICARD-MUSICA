// SPDX-License-Identifier: MIT
// Генератор проверки выхода: частота вывода 352.8 кГц, пик синуса 0 dBFS,
// частота по переходам через ноль, каналы, меандр без дрожания фронтов,
// импульс одной формы и времени в каждом периоде, тишина.

#include "testing.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "core/voice/engine_defs.h"
#include "player/audio/test_tone.h"

namespace {

using namespace player::audio;
using soundsinth::engine::kSampleRateHz;

std::vector<int16_t> play(const ToneParams& p, uint32_t frames) {
    std::vector<int16_t> b(2u * frames);
    test_tone_set(true, p);
    for (uint32_t at = 0; at < frames; at += 256u) {
        const uint32_t n = frames - at < 256u ? frames - at : 256u;
        test_tone_fill(b.data() + 2u * at, n);
    }
    test_tone_set(false, p);
    return b;
}

// Переходы левого канала через ноль снизу вверх: номера отсчётов.
std::vector<uint32_t> rises(const std::vector<int16_t>& b, uint32_t from) {
    std::vector<uint32_t> t;
    for (uint32_t i = from + 1u; i < b.size() / 2u; ++i) {
        if (b[2u * (i - 1u)] < 0 && b[2u * i] >= 0) t.push_back(i);
    }
    return t;
}

// Время перепада около отсчёта at - центр тяжести разностей: ступенька с
// ограниченной полосой сдвигается целиком, и центр идёт за долей отсчёта.
// Линейная интерполяция по двум отсчётам плавного фронта сама ошибалась бы
// на сотые отсчёта.
double edge_at(const std::vector<int16_t>& b, uint32_t at) {
    double m = 0, w = 0;
    for (uint32_t i = at - 12u; i < at + 12u; ++i) {
        const double d  = b[2u * i] - b[2u * (i - 1u)];
        m              += d * i;
        w              += d;
    }
    return m / w;
}

void test_tone_output_rate() {
    std::printf("test_tone_output_rate\n");
    ToneParams p;
    test_tone_set(true, p);
    CHECK_EQ(test_tone_rate(), kToneRateHz);
    test_tone_set(false, p);
    CHECK_EQ(test_tone_rate(), kSampleRateHz);
}

void test_tone_sine() {
    std::printf("test_tone_sine\n");
    ToneParams p;
    p.level                      = 0;
    const std::vector<int16_t> b = play(p, kToneRateHz);
    int peak                     = 0;
    for (uint32_t i = 0; i < kToneRateHz; ++i) {
        const int v = b[2u * i];
        if (std::abs(v) > peak) peak = std::abs(v);
        CHECK_EQ(b[2u * i + 1u], b[2u * i]);
    }
    CHECK_EQ(peak, 32767);
    const size_t n = rises(b, 0).size();
    CHECK(n >= 999 && n <= 1001);
}

void test_tone_channels() {
    std::printf("test_tone_channels\n");
    ToneParams p;
    p.channels             = ToneChannels::Antiphase;
    std::vector<int16_t> b = play(p, 1000);
    bool anti              = true;
    for (uint32_t i = 0; i < 1000; ++i) {
        anti = anti && b[2u * i + 1u] == -b[2u * i];
    }
    CHECK(anti);
    p.channels        = ToneChannels::Left;
    b                 = play(p, 1000);
    bool right_silent = true, left_loud = false;
    for (uint32_t i = 0; i < 1000; ++i) {
        right_silent = right_silent && b[2u * i + 1u] == 0;
        left_loud    = left_loud || b[2u * i] != 0;
    }
    CHECK(right_silent && left_loud);
}

// Меандр 1 кГц: 352.8 отсчёта на период, фронт попадает между отсчётами.
// Периоды по времени фронтов равны с точностью до сотой отсчёта (на
// ближайшем отсчёте разброс был бы целый отсчёт), полки - ровно уровень.
void test_tone_square_no_jitter() {
    std::printf("test_tone_square_no_jitter\n");
    ToneParams p;
    p.signal                      = ToneSignal::Square;
    const int32_t a               = test_tone_peak(p.level);
    const std::vector<int16_t> b  = play(p, kToneRateHz / 10u);
    const std::vector<uint32_t> r = rises(b, 64);
    std::vector<double> t;
    for (uint32_t i : r) {
        t.push_back(edge_at(b, i));
    }
    double lo = 1e9, hi = 0;
    for (size_t i = 1; i < t.size(); ++i) {
        lo = std::min(lo, t[i] - t[i - 1u]);
        hi = std::max(hi, t[i] - t[i - 1u]);
    }
    int over = 0;
    for (uint32_t i = 64; i < b.size() / 2u; ++i) {
        over = std::max(over, std::abs(static_cast<int>(b[2u * i])));
    }
    std::printf("  square 1 kHz: period %.4f..%.4f samples, peak %d of level %d\n", lo, hi, over, a);
    CHECK(t.size() >= 98);
    CHECK(hi - lo < 0.01);
    CHECK(std::fabs((lo + hi) / 2 - 352.8) < 0.01);
    // Середина полки - ровно уровень.
    const uint32_t mid = r[10] + 88u;
    CHECK_EQ(b[2u * mid], a);
    CHECK_EQ(a, 16422); // -6 dBFS
}

// Импульс: в каждом периоде та же площадь (сумма отсчётов) и то же время,
// какая бы доля отсчёта ни пришлась на начало периода. Площадь гуляет на
// единицы из-за округления отводов таблицы ступенек - 0.1%, не время.
void test_tone_impulse_same_shape() {
    std::printf("test_tone_impulse_same_shape\n");
    ToneParams p;
    p.signal                     = ToneSignal::Impulse;
    p.freq                       = 5; // 1 кГц
    const int32_t a              = test_tone_peak(p.level);
    const std::vector<int16_t> b = play(p, kToneRateHz / 10u);
    // Площадь и центр тяжести по окнам вокруг каждого импульса; центр - от
    // начала своего периода k * 352.8.
    int32_t lo = 1 << 30, hi = -(1 << 30);
    double clo = 1e9, chi = -1e9;
    for (uint32_t k = 2; k < 90; ++k) {
        const uint32_t c = static_cast<uint32_t>(k * 352.8);
        int32_t sum      = 0;
        double m         = 0;
        for (uint32_t i = c - 100u; i < c + 100u; ++i) {
            sum += b[2u * i];
            m   += static_cast<double>(b[2u * i]) * i;
        }
        lo                = std::min(lo, sum);
        hi                = std::max(hi, sum);
        const double cent = m / sum - k * 352.8;
        clo               = std::min(clo, cent);
        chi               = std::max(chi, cent);
    }
    std::printf("  impulse area %d..%d of level %d, centre %.4f..%.4f samples after the period start\n", lo, hi, a, clo, chi);
    CHECK(std::abs(lo - a) <= 40 && std::abs(hi - a) <= 40);
    CHECK(chi - clo < 0.01);
}

void test_tone_silence() {
    std::printf("test_tone_silence\n");
    ToneParams p;
    p.signal                     = ToneSignal::Silence;
    const std::vector<int16_t> b = play(p, 500);
    bool zero                    = true;
    for (int16_t v : b) {
        zero = zero && v == 0;
    }
    CHECK(zero);
}

} // namespace

void run_test_tone_tests() {
    test_tone_output_rate();
    test_tone_sine();
    test_tone_channels();
    test_tone_square_no_jitter();
    test_tone_impulse_same_shape();
    test_tone_silence();
}
