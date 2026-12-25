// SPDX-License-Identifier: MIT
#pragma once

// Большие сэмплы, которые звучат, пока грузятся (tracker::SampleStream), и
// выбор срочного: следующий сэмпл плана или хвост уже открытого. Срок хвоста
// - когда голос дочитает до незагруженного при высоте первой ноты.
//
// Только для источника, который встаёт на любое смещение даром (ByPlayback).

#include <cstdint>

#include "core/memory/track_memory.h"
#include "core/model/song.h"
#include "core/tracker/sample_stream.h"
#include "player/load/sample_prefetch.h"

namespace player::load {

struct ProgressiveLoader;

// Меньший сэмпл грузится целиком: 128 КБ - около секунды чтения.
inline constexpr uint32_t kStreamMinBytes = 128u * 1024u;
// Сколько хвост должен опережать голос: самый большой кусок - блок IT.
inline constexpr uint32_t kStreamLeadBytes = 32u * 1024u;
// Занятые все потоки держат очередь плана на следующем большом сэмпле, а с ним
// и мелкие за ним. Больших на трек в it/big бывает до 15.
inline constexpr uint8_t kStreamsMax = 16;
// Столько подряд из одного сэмпла: переход к другому заново читает начатое
// окно хоста.
inline constexpr uint32_t kStreamRunBytes = 32u * 1024u;

struct SampleStreams {
    soundsinth::tracker::SampleStream s[kStreamsMax];
    bool enabled = false;
    bool busy    = false; // есть открытые: витку Core1 без захода во флеш
    // Поток, который читается сейчас, и где начат его отрезок. Место раньше
    // начала (слот занял другой сэмпл) - уже не этот отрезок.
    uint8_t current    = 0;
    uint32_t run_start = 0;
    // Для журнала: открыто; кусков и целых сэмплов после срока; худшее
    // опоздание в кадрах.
    uint16_t opened     = 0;
    uint16_t late       = 0;
    uint16_t late_whole = 0;
    uint32_t worst_late = 0;
    uint64_t due_frame  = 0; // срок куска, выбранного stream_due

    void note_late(uint32_t played, uint64_t due, uint16_t& count) {
        if (played <= due) return;
        const auto by = static_cast<uint32_t>(played - due);
        ++count;
        if (by > worst_late) worst_late = by;
    }
    bool any() const {
        for (const auto& e : s) {
            if (e.active()) return true;
        }
        return false;
    }
    bool holds(uint16_t sample) const {
        for (const auto& e : s) {
            if (e.active() && e.sample_index == sample) return true;
        }
        return false;
    }
    soundsinth::tracker::SampleStream* free_slot() {
        for (auto& e : s) {
            if (!e.active()) return &e;
        }
        return nullptr;
    }
};

inline uint32_t stream_done_bytes(const soundsinth::tracker::SampleStream& e, const soundsinth::model::Song& song) {
    return e.file_pos - song.samples[e.sample_index].file_offset;
}

// Этот сэмпл стоит открыть потоком: большой и срок известен.
bool stream_worth(const SampleStreams& st, const UseMap& map, uint16_t sample);

// Поток, чей хвост нужнее следующего сэмпла плана; nullptr - грузить план.
soundsinth::tracker::SampleStream* stream_due(SampleStreams& st, const ProgressiveLoader& pl, const soundsinth::model::Song& song);

} // namespace player::load
