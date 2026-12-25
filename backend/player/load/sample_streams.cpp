// SPDX-License-Identifier: MIT
#include "player/load/sample_streams.h"

#include "platform/compiler.h"

#include "player/load/progressive_loader.h"

namespace player::load {

SOUNDSINTH_COLD bool stream_worth(const SampleStreams& st, const UseMap& map, uint16_t sample) {
    return st.enabled && map.timing != nullptr && map.timing[sample].source_bytes >= kStreamMinBytes && map.timing[sample].bytes_per_kframe != 0;
}

// Кадр, на котором голос дочитает до незагруженного.
SOUNDSINTH_COLD SOUNDSINTH_NOINLINE uint64_t due_frame_of(const soundsinth::tracker::SampleStream& e, const ProgressiveLoader& pl,
                                                          const soundsinth::model::Song& song) {
    const SampleTiming& t = pl.use_map.timing[e.sample_index];
    return t.first_frame + static_cast<uint64_t>(stream_done_bytes(e, song)) * 1024u / t.bytes_per_kframe;
}

SOUNDSINTH_COLD soundsinth::tracker::SampleStream* stream_due(SampleStreams& st, const ProgressiveLoader& pl, const soundsinth::model::Song& song) {
    if (auto& cur = st.s[st.current]; cur.active() && cur.file_pos - st.run_start < kStreamRunBytes) {
        st.due_frame = due_frame_of(cur, pl, song);
        return &cur;
    }
    soundsinth::tracker::SampleStream* best = nullptr;
    uint64_t best_frame                     = 0;
    for (auto& e : st.s) {
        if (!e.active()) continue;
        const uint64_t frame = due_frame_of(e, pl, song);
        if (best == nullptr || frame < best_frame) {
            best       = &e;
            best_frame = frame;
        }
    }
    st.due_frame = best_frame;
    if (best == nullptr) return nullptr;
    if (pl.plan_next < pl.plan_count) {
        const uint16_t next = pl.arrays.indices[pl.plan_next];
        // Следующий сэмпл срочнее. Большому при занятых потоках сперва освободить место.
        const bool blocked = stream_worth(st, pl.use_map, next) && st.free_slot() == nullptr;
        if (best_frame > pl.use_map.timing[next].first_frame && !blocked) return nullptr;
    }
    st.current   = static_cast<uint8_t>(best - st.s);
    st.run_start = best->file_pos;
    return best;
}

} // namespace player::load
