// SPDX-License-Identifier: MIT
#pragma once

// Когда начинать звук: загрузка сэмплов идёт дальше под музыку, и старт
// разрешён, как только остаток плана успевает к своим нотам. Сроки нот
// собирает проход длительности (UseMap::timing).

#include <cstdint>

#include "core/memory/psram_store.h"
#include "core/model/song.h"
#include "player/load/progressive_loader.h"
#include "player/load/sample_prefetch.h"
#include "player/load/sample_streams.h"

namespace player::load {

// Прогноз скорости источника, пока своего замера нет: плата с карты и с
// дискеты грузит 100-129 КБ/с.
inline constexpr uint32_t kStartGuessBytesPerSec = 75000;
// С этого объёма прогноз - измеренная скорость без kStartMarginPercent.
inline constexpr uint32_t kStartMeasureBytes  = 256u * 1024u;
inline constexpr uint32_t kStartMarginPercent = 20;
// Дольше ради ещё не сыгранного не ждать, если первые позиции уже в памяти.
inline constexpr uint32_t kStartWaitMaxUs = 30'000'000;

struct StartGate {
    uint16_t prefetch_count = 0;     // сэмплов первых позиций, с начала плана
    bool may_wait           = false; // ждать и сверх них: порядок загрузки - порядок нот
    uint32_t planned_bytes  = 0;     // в файле, по сэмплам плана до counted
    uint16_t counted        = 0;
    uint32_t loaded_bytes   = 0; // из них прочитано
};

// Прогноз скорости остатка, байт/с.
uint32_t start_forecast(const StartGate& g, uint32_t elapsed_us);

// true - звук можно начинать. Звать перед каждым шагом загрузки; elapsed_us -
// с начала загрузки сэмплов. Без сроков (UseMap::timing) - по
// prefetch_count.
bool start_ready(StartGate& g, const ProgressiveLoader& pl, const SampleStreams& streams, const soundsinth::model::Song& song,
                 const soundsinth::memory::PsramStore& psram, uint32_t elapsed_us);

} // namespace player::load
