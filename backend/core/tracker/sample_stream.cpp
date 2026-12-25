// SPDX-License-Identifier: MIT
#include "core/tracker/sample_stream.h"

#include "platform/compiler.h"

#include "core/memory/track_memory.h"
#include "core/tracker/binary_reader.h"
#include "core/tracker/it.h"

namespace soundsinth::tracker {

SOUNDSINTH_COLD bool stream_open(SampleStream& s, memory::TrackMemory& mem, const model::Song& song, uint16_t sample_index, const char** reason_out) {
    auto fail = [&](const char* msg) {
        if (reason_out) *reason_out = msg;
        s.packer.reset();
        return false;
    };
    const model::SampleDescriptor& sd = song.samples[sample_index];
    const char* refusal               = it::is_compressed(sd) ? nullptr : pcm_refusal(sd);
    if (refusal != nullptr) return fail(refusal);
    s.sample_index = sample_index;
    s.file_pos     = sd.file_offset;
    s.cursor       = PcmCursor{};
    s.packer.emplace(make_packer(mem, sd));
    if (!s.packer->reserve(sd.length_samples)) return fail(kPsramFull);
    if (memory::sample_cache_alloc_slot(mem.sample_cache, sample_index, s.packer->first_page(), s.packer->checkpoint_first_page()) == nullptr) {
        memory::psram_free_chain(mem.psram, s.packer->first_page());
        return fail(memory::kSampleCatalogFull);
    }
    return true;
}

SOUNDSINTH_COLD bool stream_step(SampleStream& s, io::ByteSource src, memory::TrackMemory& mem, const model::Song& song, const char** reason_out) {
    if (!s.packer) return false;
    codec::SamplePacker& packer       = *s.packer;
    const model::SampleDescriptor& sd = song.samples[s.sample_index];
    const char* reason                = nullptr;
    bool ok                           = false;
    uint8_t* scratch                  = memory::scratch_take(mem.scratch, memory::Scratch::SampleRepack, memory::kSampleRepackBufferBytes);
    if (scratch == nullptr) {
        reason = "resident memory overflowed (repack buffer)";
    } else {
        BinaryReader r(src);
        if (!r.seek(s.file_pos)) {
            reason = "cannot seek to sample data";
        } else if (it::is_compressed(sd)) {
            ok = it::pack_compressed_block(r, sd, s.cursor.written, packer, scratch, &reason);
        } else {
            ok = pack_pcm_chunk(r, sd, s.cursor, packer, scratch, &reason);
        }
        s.file_pos = r.tell();
        memory::scratch_leave(mem.scratch, memory::Scratch::SampleRepack);
    }
    if (ok && s.cursor.written < sd.source_length_samples) return true;
    // Цепочка в каталоге с открытия: finish только добирает хвост.
    const codec::PackResult result = packer.finish();
    s.packer.reset();
    if (ok && !result.ok) {
        ok     = false;
        reason = result.error;
    }
    if (!ok && reason_out != nullptr) *reason_out = reason;
    return ok;
}

} // namespace soundsinth::tracker
