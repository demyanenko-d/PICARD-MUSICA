// SPDX-License-Identifier: MIT
#pragma once

// Компандированная 8-битная дельта - резидентный формат 16-битных сэмплов.
// Линейная дельта +-127 на резких перепадах упирается в потолок (лесенка);
// здесь шаг растёт до полной шкалы, малые дельты точны до 1.
//
// Байт-код - номер ступени со знаком: 0 - нулевая дельта, 1..127 - ступени
// вверх, -1..-127 - они же вниз, -128 - вниз на всю шкалу. Состояние - один
// predictor, он же контрольная точка; кодировщик прогоняет декодер после
// каждого байта.
//
// Таблиц ступеней восемь, у каждой страницы PSRAM своя (psram_page_tag):
// тихому месту - мелкие ступени, громкому - густые там, где его дельты.
// Шум на 6..9 дБ ниже, чем с одной таблицей. Нулевая таблица - общая: через
// 1 до 18, дальше каждая больше прошлой на 7.1%, верхняя 32747. Она берёт
// любой скачок; у остальных верх бывает низким, и выбирать их можно только
// по всем отсчётам страницы.

#include <cstdint>

#include "platform/hot_path.h"

#include "util/saturate.h"

#include "core/memory/psram_alloc.h"

namespace soundsinth::codec::dpcm8 {

struct Dpcm8State {
    int16_t predictor = 0;
};

// Контрольная точка в PSRAM - то же состояние, 2 байта.
using Dpcm8Checkpoint = Dpcm8State;
static_assert(sizeof(Dpcm8Checkpoint) == 2, "the checkpoint layout in PSRAM");

inline constexpr uint32_t kCheckpointIntervalSamples = 256;
// Точек у сэмпла длиной length_samples: по одной на начало каждого блока.
inline constexpr uint32_t checkpoint_count(uint32_t length_samples) {
    return (length_samples + kCheckpointIntervalSamples - 1u) / kCheckpointIntervalSamples;
}
// Блок - байт на отсчёт, kCheckpointIntervalSamples байт: блоков (и точек на
// кусок записи) на страницу PSRAM; ни блок, ни точка не пересекают страницу.
inline constexpr uint32_t kBlocksPerPage = memory::kPsramPageBytes / kCheckpointIntervalSamples;
static_assert(memory::kPsramPageBytes % kCheckpointIntervalSamples == 0, "a Dpcm8 block does not cross a page");
static_assert(memory::kPsramPageBytes % sizeof(Dpcm8Checkpoint) == 0, "a point does not cross a page");

// Ступени нулевой таблицы строятся накоплением: шаг - не меньше единицы и не меньше
// kLevelGrowth / 65536 от уже набранного, счёт в долях 1 / 2^kLevelFracBits.
// Кодировщик и декодер обязаны совпадать, поэтому числа только здесь.
inline constexpr uint32_t kDeltaTables   = 8;
inline constexpr int32_t kLevels         = 128; // с нулевой
inline constexpr uint32_t kLevelGrowth   = 4674;
inline constexpr uint32_t kLevelFracBits = 4;
inline constexpr uint32_t level_step(uint32_t sum) {
    const uint32_t grown = sum * kLevelGrowth >> 16;
    return grown > (1u << kLevelFracBits) ? grown : 1u << kLevelFracBits;
}
// Ступень по набранной сумме, к ближайшему.
inline constexpr int32_t level_value(uint32_t sum) {
    return static_cast<int32_t>((sum + (1u << kLevelFracBits) / 2u) >> kLevelFracBits);
}
static_assert((32768ull << kLevelFracBits) * kLevelGrowth <= 0xffffffffull, "the level sum is counted in 32 bits");

namespace detail {

// Таблицы на все 256 кодов -> дельта. В SRAM, иначе каждое чтение
// value[table][code] шло бы по общей с PSRAM шине QMI, даже когда код декодера в
// SRAM; в .bss, а не в .data: заполняется при старте, и ни
// образа во флеше, ни места в .data. Конструктор нарочно не constexpr -
// иначе компилятор посчитает таблицу сам и положит её в .data; определение
// одно, в dpcm8.cpp, - иначе заполнение копировалось бы в каждую единицу.
struct DeltaLut {
    int16_t value[kDeltaTables][256];
    DeltaLut();
};
extern const DeltaLut kDeltaLut;

} // namespace detail

// Дельты таблицы table по байту-коду: цикл берёт указатель раз на страницу.
inline const int16_t* table_deltas(uint32_t table) {
    return detail::kDeltaLut.value[table];
}

// Один шаг декодера по значению: предиктор после байта-кода. В цикле
// предиктор живёт в регистре, в память - после цикла; через Dpcm8State&
// компилятор писал бы его на каждом байте (запись int16_t и чтение кода
// uint8_t для него могут перекрываться). В заголовке: зовётся на каждый
// отсчёт голоса из другой единицы трансляции, LTO выключен.
inline int32_t decode_step(const int16_t* deltas, int32_t predictor, uint8_t code) {
    return util::sat_s16(predictor + deltas[code]);
}

// Декодирует один байт-код; им же пользуется кодировщик.
inline int16_t decode_delta(uint8_t code, Dpcm8State& state, uint32_t table = 0) {
    state.predictor = static_cast<int16_t>(decode_step(table_deltas(table), state.predictor, code));
    return state.predictor;
}

// Байт-код под sample относительно state.predictor: ближайшая ступень, при
// равной ошибке - меньшая.
uint8_t quantize_sample(int16_t sample, const Dpcm8State& state, uint32_t table = 0);

// Выбор таблицы под страницу: её отсчёты кодируются всеми таблицами сразу от
// одного предиктора, лучшая - с меньшей суммой квадратов ошибки. Подавать
// можно кусками; кодирование - вторым проходом.
class TableTrial {
public:
    explicit TableTrial(const Dpcm8State& state);
    void feed(const int16_t* samples, uint32_t count);
    uint32_t best() const;

private:
    int32_t predictor_[kDeltaTables];
    uint64_t error_[kDeltaTables] = {};
};

// Кодирует таблицей table sample_count моно-отсчётов int16 в sample_count байт и
// контрольные точки через каждые kCheckpointIntervalSamples (состояние
// перед отсчётом с абсолютным индексом, кратным 256). Возвращает число
// записанных точек. checkpoints_capacity >= ceil(sample_count /
// kCheckpointIntervalSamples), иначе часть точек не запишется (байты всё
// равно все).
//
// Потоковый режим (перепаковка большого сэмпла кусками): state - вход и
// выход, для первого куска Dpcm8State{} (predictor = 0).
// global_sample_offset - абсолютная позиция первого отсчёта вызова от
// начала сэмпла.
uint32_t encode_block(const int16_t* samples, uint32_t sample_count, uint32_t global_sample_offset, Dpcm8State& state, int8_t* dpcm_out,
                      Dpcm8Checkpoint* checkpoints_out, uint32_t checkpoints_capacity, uint32_t table = 0);

// Декодирует ровно sample_count отсчётов от состояния state (обычно из
// контрольной точки) в samples_out.
void decode_block(const int8_t* dpcm_in, uint32_t sample_count, Dpcm8State state, int16_t* samples_out, uint32_t table = 0);

} // namespace soundsinth::codec::dpcm8
