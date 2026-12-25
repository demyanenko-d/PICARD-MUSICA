// SPDX-License-Identifier: MIT
#include "player/load/start_gate.h"

#include "platform/compiler.h"

#include "core/codec/loop_unroll.h" // resident_pages
#include "core/sample_rate.h"

namespace player::load {

namespace {

struct Pending {
    const SampleTiming* timing = nullptr;
    uint32_t done              = 0; // уже прочитано
    bool stream                = false;
};

// Недогруженное: потоки, за ними сэмплы плана с plan_next до первого, которому
// нет места, - дальние вернёт вытеснение уже под звук.
struct Rest {
    const ProgressiveLoader& pl;
    const SampleStreams& streams;
    const soundsinth::model::Song& song;
    uint16_t plan_end = 0;

    uint32_t count() const { return kStreamsMax + static_cast<uint32_t>(plan_end - pl.plan_next); }
    // timing nullptr - поток свободен.
    Pending at(uint32_t i) const {
        if (i < kStreamsMax) {
            const auto& e = streams.s[i];
            return e.active() ? Pending{&pl.use_map.timing[e.sample_index], stream_done_bytes(e, song), true} : Pending{};
        }
        const uint16_t idx = pl.arrays.indices[pl.plan_next + (i - kStreamsMax)];
        return Pending{&pl.use_map.timing[idx], 0u, stream_worth(streams, pl.use_map, idx)};
    }
};

// Сколько ещё прочитать к кадру frame, чтобы не опоздать.
SOUNDSINTH_COLD SOUNDSINTH_NOINLINE uint64_t due_bytes(const Rest& rest, uint64_t frame) {
    uint64_t sum = 0;
    for (uint32_t i = 0; i < rest.count(); ++i) {
        const Pending p = rest.at(i);
        if (p.timing == nullptr || p.timing->first_frame > frame) continue;
        uint64_t need = p.timing->source_bytes;
        if (p.stream) {
            const uint64_t played = (frame - p.timing->first_frame) * p.timing->bytes_per_kframe / 1024u + kStreamLeadBytes;
            if (played < need) need = played;
        }
        if (need > p.done) sum += need - p.done;
    }
    return sum;
}

SOUNDSINTH_COLD SOUNDSINTH_NOINLINE bool rest_in_time(Rest& rest, uint32_t free_pages, uint32_t speed) {
    uint32_t pages = 0;
    for (rest.plan_end = rest.pl.plan_next; rest.plan_end < rest.pl.plan_count; ++rest.plan_end) {
        const soundsinth::model::SampleDescriptor& sd  = rest.song.samples[rest.pl.arrays.indices[rest.plan_end]];
        pages                                         += soundsinth::codec::resident_pages(sd.resident_encoding, sd.length_samples);
        if (pages > free_pages) break;
    }
    const uint64_t horizon = due_bytes(rest, UINT32_MAX) * soundsinth::kSampleRateHz / speed; // позже этого кадра успевает всё
    // Потребность растёт скачком на первой ноте и ровно до конца сэмпла:
    // хватает проверки в этих двух кадрах каждого.
    for (uint32_t i = 0; i < rest.count(); ++i) {
        const Pending p = rest.at(i);
        if (p.timing == nullptr) continue;
        uint64_t frame = p.timing->first_frame;
        for (uint32_t end = 0; end < 2u; ++end) {
            if (frame < horizon && due_bytes(rest, frame) * soundsinth::kSampleRateHz > frame * speed) return false;
            if (!p.stream || p.timing->source_bytes <= kStreamLeadBytes) break;
            frame += static_cast<uint64_t>(p.timing->source_bytes - kStreamLeadBytes) * 1024u / p.timing->bytes_per_kframe;
        }
    }
    return true;
}

} // namespace

SOUNDSINTH_COLD uint32_t start_forecast(const StartGate& g, uint32_t elapsed_us) {
    if (g.loaded_bytes < kStartMeasureBytes || elapsed_us == 0) return kStartGuessBytesPerSec;
    const uint64_t measured = static_cast<uint64_t>(g.loaded_bytes) * 1'000'000u / elapsed_us;
    const uint64_t forecast = measured * (100u - kStartMarginPercent) / 100u;
    return forecast != 0 ? static_cast<uint32_t>(forecast) : 1u;
}

SOUNDSINTH_COLD bool start_ready(StartGate& g, const ProgressiveLoader& pl, const SampleStreams& streams, const soundsinth::model::Song& song,
                                 const soundsinth::memory::PsramStore& psram, uint32_t elapsed_us) {
    const bool prefetched = pl.plan_next >= g.prefetch_count;
    if (pl.use_map.timing == nullptr) return prefetched;
    for (; g.counted < pl.plan_next; ++g.counted) {
        g.planned_bytes += pl.use_map.timing[pl.arrays.indices[g.counted]].source_bytes;
    }
    g.loaded_bytes = g.planned_bytes;
    for (const auto& e : streams.s) {
        if (e.active()) g.loaded_bytes -= pl.use_map.timing[e.sample_index].source_bytes - stream_done_bytes(e, song);
    }
    if (prefetched && (!g.may_wait || elapsed_us >= kStartWaitMaxUs)) return true;
    Rest rest{pl, streams, song};
    return rest_in_time(rest, soundsinth::memory::psram_free_page_count(psram), start_forecast(g, elapsed_us));
}

} // namespace player::load
