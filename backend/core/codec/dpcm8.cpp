// SPDX-License-Identifier: MIT
#include "core/codec/dpcm8.h"

namespace soundsinth::codec::dpcm8 {

namespace {

constexpr int16_t kTrainedLevels[kDeltaTables - 1][kLevels - 1] = {
#include "core/codec/dpcm8_levels.inc"
};

// Все ступени одной таблицы, с нулевой.
struct Levels {
    int32_t value[kLevels] = {};
};
constexpr Levels table_levels(uint32_t table) {
    Levels levels;
    uint32_t sum = 0;
    for (int32_t k = 0; k < kLevels; ++k) {
        if (table == 0) {
            levels.value[k]  = level_value(sum);
            sum             += level_step(sum);
        } else {
            levels.value[k] = k == 0 ? 0 : kTrainedLevels[table - 1][k - 1];
        }
    }
    return levels;
}

} // namespace

namespace detail {

DeltaLut::DeltaLut() {
    for (uint32_t t = 0; t < kDeltaTables; ++t) {
        const Levels levels = table_levels(t);
        for (int32_t k = 0; k < kLevels; ++k) {
            value[t][k]                        = static_cast<int16_t>(levels.value[k]);
            value[t][static_cast<uint8_t>(-k)] = static_cast<int16_t>(-levels.value[k]);
        }
        value[t][128] = -32768;
    }
}
const DeltaLut kDeltaLut;

} // namespace detail

namespace {

// С какой ступени искать ближайшую: величина до 16 - сама себе номер, дальше
// по старшему биту и трём битам за ним.
constexpr uint32_t kSeekFracBits = 3;
constexpr uint32_t kSeekFracs    = 1u << kSeekFracBits;
constexpr uint32_t seek_octave(uint32_t magnitude) {
#if defined(__GNUC__)
    return magnitude < kSeekFracs ? 0u : 31u - kSeekFracBits - static_cast<uint32_t>(__builtin_clz(magnitude));
#else
    uint32_t octave = 0;
    while ((magnitude >> octave) >= 2u * kSeekFracs) {
        ++octave;
    }
    return octave;
#endif
}
constexpr uint32_t seek_index(uint32_t magnitude) {
    const uint32_t octave = seek_octave(magnitude);
    return (octave << kSeekFracBits) + (magnitude >> octave);
}
// Наименьшая величина с этим номером.
constexpr uint32_t seek_from(uint32_t index) {
    if (index < 2u * kSeekFracs) return index;
    const uint32_t octave = (index >> kSeekFracBits) - 1u;
    return ((index & (kSeekFracs - 1u)) + kSeekFracs) << octave;
}
constexpr uint32_t kMaxMagnitude = 32768;
struct SeekStart {
    uint8_t level[kDeltaTables][seek_index(kMaxMagnitude) + 1] = {};
};
constexpr SeekStart kSeekStart = [] {
    SeekStart start;
    for (uint32_t t = 0; t < kDeltaTables; ++t) {
        const Levels levels = table_levels(t);
        int32_t k           = 0;
        for (uint32_t i = 0; i <= seek_index(kMaxMagnitude); ++i) {
            // Последняя ступень не выше начала доли.
            while (k + 1 < kLevels && levels.value[k + 1] <= static_cast<int32_t>(seek_from(i))) {
                ++k;
            }
            start.level[t][i] = static_cast<uint8_t>(k);
        }
    }
    return start;
}();

// Байт-код под остаток residual; deltas и seek - одной таблицы.
inline uint8_t nearest_code(int32_t residual, const int16_t* deltas, const uint8_t* seek) {
    const bool negative = residual < 0;
    int32_t m           = negative ? -residual : residual;
    if (m > static_cast<int32_t>(kMaxMagnitude)) m = kMaxMagnitude;
    int32_t k = seek[seek_index(static_cast<uint32_t>(m))];
    while (k + 1 < kLevels && m - deltas[k] > deltas[k + 1] - m) {
        ++k;
    }
    if (negative && m - deltas[k] > static_cast<int32_t>(kMaxMagnitude) - m) k = kLevels; // -128: вся шкала вниз
    return static_cast<uint8_t>(negative ? -k : k);
}

} // namespace

uint8_t quantize_sample(int16_t sample, const Dpcm8State& state, uint32_t table) {
    return nearest_code(static_cast<int32_t>(sample) - state.predictor, table_deltas(table), kSeekStart.level[table]);
}

TableTrial::TableTrial(const Dpcm8State& state) {
    for (int32_t& p : predictor_) {
        p = state.predictor;
    }
}

void TableTrial::feed(const int16_t* samples, uint32_t count) {
    for (uint32_t t = 0; t < kDeltaTables; ++t) {
        const int16_t* deltas = table_deltas(t);
        const uint8_t* seek   = kSeekStart.level[t];
        int32_t predictor     = predictor_[t];
        uint64_t error        = error_[t];
        for (uint32_t i = 0; i < count; ++i) {
            predictor            = decode_step(deltas, predictor, nearest_code(samples[i] - predictor, deltas, seek));
            const int32_t miss   = samples[i] - predictor;
            const uint32_t size  = static_cast<uint32_t>(miss < 0 ? -miss : miss); // до 65535
            error               += size * size;
        }
        predictor_[t] = predictor;
        error_[t]     = error;
    }
}

uint32_t TableTrial::best() const {
    uint32_t best = 0;
    for (uint32_t t = 1; t < kDeltaTables; ++t) {
        if (error_[t] < error_[best]) best = t;
    }
    return best;
}

uint32_t encode_block(const int16_t* samples, uint32_t sample_count, uint32_t global_sample_offset, Dpcm8State& state, int8_t* dpcm_out,
                      Dpcm8Checkpoint* checkpoints_out, uint32_t checkpoints_capacity, uint32_t table) {
    uint32_t checkpoint_count = 0;
    for (uint32_t i = 0; i < sample_count; ++i) {
        if ((global_sample_offset + i) % kCheckpointIntervalSamples == 0 && checkpoint_count < checkpoints_capacity) {
            checkpoints_out[checkpoint_count++] = state;
        }

        const uint8_t code = quantize_sample(samples[i], state, table);
        decode_delta(code, state, table); // кодировщик повторяет путь декодера
        dpcm_out[i] = static_cast<int8_t>(code);
    }
    return checkpoint_count;
}

void decode_block(const int8_t* dpcm_in, uint32_t sample_count, Dpcm8State state, int16_t* samples_out, uint32_t table) {
    for (uint32_t i = 0; i < sample_count; ++i) {
        samples_out[i] = decode_delta(static_cast<uint8_t>(dpcm_in[i]), state, table);
    }
}

} // namespace soundsinth::codec::dpcm8
