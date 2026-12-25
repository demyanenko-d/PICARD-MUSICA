// SPDX-License-Identifier: MIT
#include "testing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "core/codec/dpcm8.h"

using namespace soundsinth::codec::dpcm8;

namespace {

void test_roundtrip_bounded_error() {
    std::printf("test_dpcm8_roundtrip_bounded_error\n");

    // Период 2000 сэмплов, амплитуда 8000: перепад между соседними сэмплами
    // (амплитуда*2*pi/период ~ 25) попадает на ступени с шагом 1..2,
    // ошибка ожидается очень маленькой.
    constexpr uint32_t kN = 4000;
    std::vector<int16_t> samples(kN);
    for (uint32_t i = 0; i < kN; ++i) {
        samples[i] = static_cast<int16_t>(8000.0 * std::sin(2.0 * 3.14159265358979 * i / 2000.0));
    }

    std::vector<int8_t> dpcm(kN);
    std::vector<Dpcm8Checkpoint> checkpoints((kN + kCheckpointIntervalSamples - 1) / kCheckpointIntervalSamples);
    uint32_t checkpoint_count = 0;
    Dpcm8State encode_state;
    checkpoint_count = encode_block(samples.data(), kN, 0, encode_state, dpcm.data(), checkpoints.data(), static_cast<uint32_t>(checkpoints.size()));
    CHECK_EQ(checkpoint_count, static_cast<uint32_t>(checkpoints.size()));

    std::vector<int16_t> decoded(kN);
    decode_block(dpcm.data(), kN, Dpcm8State{}, decoded.data());

    double sum_abs_err = 0;
    for (uint32_t i = 0; i < kN; ++i) {
        sum_abs_err += std::abs(static_cast<int>(decoded[i]) - static_cast<int>(samples[i]));
    }
    const double avg_abs_err = sum_abs_err / kN;
    CHECK(avg_abs_err < 3.0);
}

void test_roundtrip_full_scale_high_frequency_much_better_than_flat_dpcm() {
    std::printf("test_dpcm8_roundtrip_full_scale_high_frequency_much_better_than_flat_dpcm\n");

    // Резкий сигнал из жалобы пользователя на старый плоский DPCM8 (+-127):
    // период 97 сэмплов, амплитуда 8000, пиковый перепад между соседними
    // сэмплами ~518 - заведомо за пределами старого диапазона +-127 (был бы
    // систематический slope overload на каждом шаге около нулей синусоиды).
    // Компандированная схема (верхний масштаб 2048) должна пройти этот сигнал
    // на порядок точнее.
    constexpr uint32_t kN = 2000;
    std::vector<int16_t> samples(kN);
    for (uint32_t i = 0; i < kN; ++i) {
        samples[i] = static_cast<int16_t>(8000.0 * std::sin(2.0 * 3.14159265358979 * i / 97.0));
    }

    std::vector<int8_t> dpcm(kN);
    std::vector<Dpcm8Checkpoint> checkpoints((kN + kCheckpointIntervalSamples - 1) / kCheckpointIntervalSamples);
    uint32_t checkpoint_count = 0;
    Dpcm8State encode_state;
    checkpoint_count = encode_block(samples.data(), kN, 0, encode_state, dpcm.data(), checkpoints.data(), static_cast<uint32_t>(checkpoints.size()));

    std::vector<int16_t> decoded(kN);
    decode_block(dpcm.data(), kN, Dpcm8State{}, decoded.data());

    double sum_abs_err = 0;
    for (uint32_t i = 0; i < kN; ++i) {
        sum_abs_err += std::abs(static_cast<int>(decoded[i]) - static_cast<int>(samples[i]));
    }
    const double avg_abs_err = sum_abs_err / kN;
    // Старый плоский DPCM8 (+-127) на этом же сигнале (см. историю файла)
    // давал систематическую "лесенку", средняя ошибка была бы порядка сотен.
    // Порог на порядок меньше, с запасом.
    CHECK(avg_abs_err < 60.0);
}

void test_checkpoint_resume_matches_full_decode_exactly() {
    std::printf("test_dpcm8_checkpoint_resume_matches_full_decode_exactly\n");

    constexpr uint32_t kN = 1000;
    std::vector<int16_t> samples(kN);
    for (uint32_t i = 0; i < kN; ++i) {
        // Резкие скачки, чтобы состояние (predictor) заметно менялось между
        // чекпоинтами и разные масштабы задействовались по очереди.
        samples[i] = static_cast<int16_t>(((i * 6151) % 20000) - 10000);
    }

    std::vector<int8_t> dpcm(kN);
    std::vector<Dpcm8Checkpoint> checkpoints((kN + kCheckpointIntervalSamples - 1) / kCheckpointIntervalSamples);
    uint32_t checkpoint_count = 0;
    Dpcm8State encode_state;
    checkpoint_count = encode_block(samples.data(), kN, 0, encode_state, dpcm.data(), checkpoints.data(), static_cast<uint32_t>(checkpoints.size()));

    std::vector<int16_t> full_decoded(kN);
    decode_block(dpcm.data(), kN, Dpcm8State{}, full_decoded.data());

    // Чекпоинт k=2 (позиция 512) - состояние перед декодированием сэмпла 512.
    // Декодирование с этой точки должно точно (оба пути идут через один и тот
    // же код декодера) совпасть с соответствующим срезом полного
    // декодирования с нуля.
    const uint32_t k            = 2;
    const uint32_t start_sample = k * kCheckpointIntervalSamples;
    CHECK(start_sample < kN);
    CHECK(k < checkpoint_count);

    const Dpcm8State resume_state{checkpoints[k].predictor};
    const uint32_t resume_count = kN - start_sample;
    std::vector<int16_t> resumed(resume_count);
    decode_block(dpcm.data() + start_sample, resume_count, resume_state, resumed.data());

    for (uint32_t i = 0; i < resume_count; ++i) {
        CHECK_EQ(resumed[i], full_decoded[start_sample + i]);
    }

    // Чекпоинт 0 - канонический старт потока {predictor=0}, не особый случай.
    CHECK_EQ(checkpoints[0].predictor, static_cast<int16_t>(0));
}

void test_every_code_is_its_own_delta() {
    std::printf("test_dpcm8_every_code_is_its_own_delta\n");
    for (uint32_t table = 0; table < kDeltaTables; ++table) {
        std::vector<int32_t> deltas(table_deltas(table), table_deltas(table) + 256);
        std::sort(deltas.begin(), deltas.end());
        CHECK(std::adjacent_find(deltas.begin(), deltas.end()) == deltas.end());
        CHECK_EQ(table_deltas(table)[0], static_cast<int16_t>(0));
        CHECK_EQ(deltas.front(), -32768);
    }
}

// Быстрый поиск ступени против перебора всех 256 кодов на всех остатках.
void test_quantizer_picks_the_nearest_code() {
    std::printf("test_dpcm8_quantizer_picks_the_nearest_code\n");
    uint32_t worse = 0;
    for (uint32_t table = 0; table < kDeltaTables; ++table) {
        const int16_t* deltas = table_deltas(table);
        std::vector<int32_t> sorted(deltas, deltas + 256);
        std::sort(sorted.begin(), sorted.end());
        for (const int16_t pred : {int16_t(-32768), int16_t(0), int16_t(32767)}) {
            const Dpcm8State state{pred};
            for (int32_t target = -32768; target <= 32767; ++target) {
                const int32_t want = target - pred;
                const auto above   = std::lower_bound(sorted.begin(), sorted.end(), want);
                int32_t best       = 1 << 30;
                if (above != sorted.end()) best = *above - want;
                if (above != sorted.begin()) best = std::min(best, want - *(above - 1));
                const uint8_t code = quantize_sample(static_cast<int16_t>(target), state, table);
                if (std::abs(want - deltas[code]) != best) ++worse;
            }
        }
    }
    CHECK_EQ(worse, 0u);
}

// Выбор таблицы: та же, что у полного кодирования каждой из них, и
// подача кусками ничего не меняет.
void test_table_trial_finds_the_quietest_table() {
    std::printf("test_dpcm8_table_trial_finds_the_quietest_table\n");
    constexpr uint32_t kN = 1024;
    for (const double amplitude : {3.0, 40.0, 900.0, 7000.0, 30000.0}) {
        std::vector<int16_t> src(kN);
        for (uint32_t i = 0; i < kN; ++i)
            src[i] = static_cast<int16_t>(amplitude * std::sin(i * 0.31) * std::sin(i * 0.0047 + 0.4));
        const Dpcm8State start{static_cast<int16_t>(src[0] / 2)};
        double best     = 1e300;
        uint32_t expect = 0;
        for (uint32_t table = 0; table < kDeltaTables; ++table) {
            std::vector<int8_t> codes(kN);
            std::vector<int16_t> out(kN);
            Dpcm8State st = start;
            encode_block(src.data(), kN, 1, st, codes.data(), nullptr, 0, table);
            decode_block(codes.data(), kN, start, out.data(), table);
            double error = 0.0;
            for (uint32_t i = 0; i < kN; ++i)
                error += std::pow(double(src[i]) - out[i], 2.0);
            if (error < best) {
                best   = error;
                expect = table;
            }
        }
        TableTrial whole(start), parts(start);
        whole.feed(src.data(), kN);
        parts.feed(src.data(), 100);
        parts.feed(src.data() + 100, kN - 100);
        CHECK_EQ(whole.best(), expect);
        CHECK_EQ(parts.best(), expect);
    }
}

void test_small_residual_is_lossless() {
    std::printf("test_dpcm8_small_residual_is_lossless\n");

    // Остаток в пределах +-18 - ступени через 1, без ошибки квантования.
    Dpcm8State state; // predictor=0
    for (int16_t target = -18; target <= 18; ++target) {
        Dpcm8State tmp = state;
        CHECK_EQ(decode_delta(quantize_sample(target, state), tmp), target);
    }
}

void test_wide_dynamic_range_handles_near_full_scale_jump() {
    std::printf("test_dpcm8_wide_dynamic_range_handles_near_full_scale_jump\n");

    // Скачок с -20000 на +20000: остаток больше верхней ступени (32747).
    // Кодировщик берёт её, не заворачивается и догоняет вторым отсчётом.
    const int16_t samples[3] = {-20000, 20000, 20000};
    Dpcm8State state;
    const int16_t after0 = decode_delta(quantize_sample(samples[0], state), state);
    CHECK(std::abs(after0 + 20000) < 20000 * 4 / 100);

    const int16_t after1 = decode_delta(quantize_sample(samples[1], state), state);
    CHECK_EQ(after1 - after0, 32747);

    const int16_t after2 = decode_delta(quantize_sample(samples[2], state), state);
    CHECK(std::abs(after2 - 20000) < 20000 * 4 / 100);
}

} // namespace

// Закреп кодировщика: байты encode_block на фиксированном сигнале и
// quantize_sample на всех остатках при трёх предикторах - одним хэшем; то же
// по таблицам дельт.
// Любая правка кодировщика меняет байты Dpcm8 в PSRAM и в собранных банках;
// тест делает её видимой. Новое число - только вместе с решением о правке.
uint32_t fnv1a(uint32_t h, uint8_t b) {
    return (h ^ b) * 16777619u;
}

void test_encoder_fingerprint() {
    std::printf("test_dpcm8_encoder_fingerprint\n");
    constexpr uint32_t kN = 65536;
    std::vector<int16_t> src(kN);
    uint32_t x = 12345;
    for (uint32_t i = 0; i < kN; ++i) {
        x = x * 1664525u + 1013904223u;
        // Смесь плавного и скачков: работают все ступени.
        src[i] = static_cast<int16_t>((i % 3000 < 1500 ? int32_t(x >> 20) - 2048 : int32_t(x >> 16) - 32768));
    }
    std::vector<int8_t> out(kN);
    std::vector<soundsinth::codec::dpcm8::Dpcm8Checkpoint> cp(kN / soundsinth::codec::dpcm8::kCheckpointIntervalSamples + 1);
    soundsinth::codec::dpcm8::Dpcm8State st{};
    soundsinth::codec::dpcm8::encode_block(src.data(), kN, 0, st, out.data(), cp.data(), static_cast<uint32_t>(cp.size()));
    uint32_t h = 2166136261u;
    for (int8_t b : out)
        h = fnv1a(h, static_cast<uint8_t>(b));
    for (const int16_t pred : {int16_t(0), int16_t(30000), int16_t(-30000)}) {
        soundsinth::codec::dpcm8::Dpcm8State s{pred};
        for (int32_t r = -65535; r <= 65535; ++r) {
            const int32_t target = int32_t(pred) + r;
            if (target < -32768 || target > 32767) continue;
            h = fnv1a(h, soundsinth::codec::dpcm8::quantize_sample(static_cast<int16_t>(target), s));
        }
    }
    std::printf("  hash 0x%08X\n", h);
    CHECK_EQ(h, 0x9d296000u);
    uint32_t levels = 2166136261u;
    for (uint32_t table = 0; table < kDeltaTables; ++table) {
        for (uint32_t code = 0; code < 256; ++code) {
            levels = fnv1a(levels, static_cast<uint8_t>(table_deltas(table)[code]));
            levels = fnv1a(levels, static_cast<uint8_t>(table_deltas(table)[code] >> 8));
        }
    }
    std::printf("  delta tables 0x%08X\n", levels);
    CHECK_EQ(levels, 0xaa352d8eu);
}

void run_dpcm8_tests() {
    test_encoder_fingerprint();
    test_roundtrip_bounded_error();
    test_roundtrip_full_scale_high_frequency_much_better_than_flat_dpcm();
    test_checkpoint_resume_matches_full_decode_exactly();
    test_every_code_is_its_own_delta();
    test_quantizer_picks_the_nearest_code();
    test_table_trial_finds_the_quietest_table();
    test_small_residual_is_lossless();
    test_wide_dynamic_range_handles_near_full_scale_jump();
}
