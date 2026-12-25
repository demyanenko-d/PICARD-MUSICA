// SPDX-License-Identifier: MIT
#include "core/tracker/pack_file_pcm.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

#include "platform/compiler.h"

#include "core/codec/loop_unroll.h"
#include "core/tracker/binary_reader.h"
#include "core/tracker/load_stats.h"
#include "core/memory/track_memory.h"
#include "core/codec/sample_pack.h"

namespace soundsinth::tracker {

namespace {

char s_reason_buf[kLoadReasonBytes];

// Сырой кусок файла -> int16 для SamplePacker. Raw8 хранит 8-битную шкалу
// как есть, без *256: 8-битные отсчёты остаются в [-128, 127].
void convert_chunk(const uint8_t* raw, uint32_t count, model::SampleEncoding encoding, bool signed_pcm, PcmCursor& cur, int16_t* out) {
    int32_t& running = cur.running;
    switch (encoding) {
        case model::SampleEncoding::Pcm8:
            for (uint32_t k = 0; k < count; ++k) {
                out[k] = static_cast<int16_t>(signed_pcm ? static_cast<int8_t>(raw[k]) : static_cast<int8_t>(raw[k] - 128));
            }
            break;
        case model::SampleEncoding::Pcm16:
            for (uint32_t k = 0; k < count; ++k) {
                const uint16_t v = static_cast<uint16_t>(raw[k * 2] | (raw[k * 2 + 1] << 8));
                out[k]           = signed_pcm ? static_cast<int16_t>(v) : static_cast<int16_t>(v - 32768);
            }
            break;
        case model::SampleEncoding::XmDelta8:
            for (uint32_t k = 0; k < count; ++k) {
                running = static_cast<int8_t>(running + static_cast<int8_t>(raw[k])); // по модулю 256
                out[k]  = static_cast<int16_t>(static_cast<int8_t>(running));
            }
            break;
        case model::SampleEncoding::XmDelta16:
            for (uint32_t k = 0; k < count; ++k) {
                const int16_t delta = static_cast<int16_t>(raw[k * 2] | (raw[k * 2 + 1] << 8));
                running             = static_cast<int16_t>(running + delta); // по модулю 65536
                out[k]              = static_cast<int16_t>(running);
            }
            break;
        case model::SampleEncoding::ModPlugAdpcm4:
            for (uint32_t k = 0; k < count; ++k) {
                const uint8_t nibble = (k % 2u == 0 ? raw[k / 2u] : raw[k / 2u] >> 4) & 0x0fu;
                running              = static_cast<int8_t>(running + cur.adpcm_table[nibble]); // по модулю 256
                out[k]               = static_cast<int16_t>(running);
            }
            break;
        default:
            break;
    }
}

// Байт в файле на count отсчётов, без таблицы ADPCM.
uint32_t chunk_bytes(model::SampleEncoding e, uint32_t count) {
    if (e == model::SampleEncoding::ModPlugAdpcm4) return (count + 1u) / 2u;
    return model::sample_is_16bit(e) ? count * 2u : count;
}

} // namespace

const char* load_reason_format(const char* plain, const char* fmt, ...) {
    if (g_tracker_load_stats.first_failure == s_reason_buf) return plain;
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(s_reason_buf, sizeof(s_reason_buf), fmt, args);
    va_end(args);
    return s_reason_buf;
}

bool resident_pages_fit(const memory::TrackMemory& mem, const model::SampleDescriptor& sd) {
    return memory::psram_free_page_count(mem.psram) >= codec::resident_pages(sd.resident_encoding, sd.length_samples);
}

const char* pcm_refusal(const model::SampleDescriptor& sd) {
    const model::SampleEncoding e = sd.encoding;
    if (e != model::SampleEncoding::Pcm8 && e != model::SampleEncoding::Pcm16 && e != model::SampleEncoding::XmDelta8 &&
        e != model::SampleEncoding::XmDelta16 && e != model::SampleEncoding::ModPlugAdpcm4) {
        return "file codec cannot be decoded";
    }
    if (sd.source_length_samples == 0) return "zero length";
    return nullptr;
}

codec::SamplePacker make_packer(memory::TrackMemory& mem, const model::SampleDescriptor& sd) {
    // Решение о кодеке уже в дескрипторе; sd.length_samples уже после
    // прореживания, поэтому из файла читается sd.source_length_samples.
    codec::SamplePacker packer(mem.psram, sd.resident_encoding, sd.decimated);
    packer.set_length(sd.length_samples);
    if (sd.loop_unroll != model::LoopUnroll::None) {
        packer.set_loop_unroll(sd.loop_unroll, sd.loop_start, loop_end_before_unroll(sd));
    }
    return packer;
}

bool pack_pcm_chunk(BinaryReader& r, const model::SampleDescriptor& sd, PcmCursor& cur, codec::SamplePacker& packer, uint8_t* scratch,
                    const char** reason_out) {
    constexpr uint32_t kChunkSamples = 4096;
    static_assert(kChunkSamples % 2u == 0, "an ADPCM byte would be split between chunks");
    static_assert(kChunkSamples * sizeof(int16_t) * 2 <= memory::kSampleRepackBufferBytes, "the repack buffer overflowed");
    auto* pcm_chunk               = reinterpret_cast<int16_t*>(scratch + kChunkSamples * sizeof(int16_t));
    const model::SampleEncoding e = sd.encoding;
    const uint32_t remaining      = sd.source_length_samples - cur.written;
    const uint32_t chunk          = std::min(remaining, kChunkSamples);
    if (e == model::SampleEncoding::ModPlugAdpcm4 && cur.written == 0) r.bytes(cur.adpcm_table, sizeof(cur.adpcm_table));
    r.bytes(scratch, chunk_bytes(e, chunk));
    if (!r.ok()) {
        // Числа отличают сэмпл за концом файла (разбор заголовков) от
        // короткого чтения (шина).
        if (reason_out) {
            *reason_out = load_reason_format("read broke off", "read broke off: sample at %lu, %lu bytes total, %lu left, file %lu",
                                             static_cast<unsigned long>(sd.file_offset), static_cast<unsigned long>(model::sample_source_bytes(sd)),
                                             static_cast<unsigned long>(chunk_bytes(e, remaining)), static_cast<unsigned long>(r.size()));
        }
        return false;
    }
    convert_chunk(scratch, chunk, e, sd.signed_pcm, cur, pcm_chunk);
    if (!packer.add_samples(pcm_chunk, chunk)) {
        if (reason_out) *reason_out = kPsramFull;
        return false;
    }
    cur.written += chunk;
    return true;
}

SOUNDSINTH_NOINLINE bool pack_file_pcm(memory::TrackMemory& mem, BinaryReader& r, const model::SampleDescriptor& sd, uint16_t sample_index,
                                       const char** reason_out) {
    // Отказ одного сэмпла: буфер сценария к этому месту не занят (или взять
    // его не удалось). scratch_release_all - только у отказа всей загрузки:
    // при догрузке она сняла бы буфер чужого владельца (ревербератор трека).
    auto fail = [&](const char* msg) {
        if (reason_out) *reason_out = msg;
        return false;
    };
    if (const char* refusal = pcm_refusal(sd)) return fail(refusal);
    // Знаковый 8-битный PCM в Raw8 - байт в байт как в файле. Если источник
    // держит эти байты страницами с начала страницы (приём GS), цепочка
    // сэмпла - его страницы, копии нет.
    if (sd.encoding == model::SampleEncoding::Pcm8 && sd.signed_pcm && sd.resident_encoding == model::ResidentEncoding::Raw8 && !sd.decimated &&
        sd.loop_unroll == model::LoopUnroll::None && r.source().pages_at != nullptr) {
        const uint16_t first = r.source().pages_at(r.source().self, sd.file_offset, sd.source_length_samples);
        if (first != memory::kPsramNoPage) {
            const uint32_t pages = memory::psram_pages_for(sd.source_length_samples);
            for (uint32_t i = 0; i < pages; ++i) {
                memory::psram_set_next(mem.psram, static_cast<uint16_t>(first + i),
                                       i + 1u < pages ? static_cast<uint16_t>(first + i + 1u) : memory::kPageChainEnd);
            }
            if (memory::sample_cache_alloc_slot(mem.sample_cache, sample_index, first) != nullptr) return true;
            return fail(memory::kSampleCatalogFull);
        }
    }
    if (!resident_pages_fit(mem, sd)) return fail(kPsramFull);
    if (!r.seek(sd.file_offset)) return fail("cannot seek to sample data");

    uint8_t* scratch = memory::scratch_take(mem.scratch, memory::Scratch::SampleRepack, memory::kSampleRepackBufferBytes);
    if (!scratch) return fail("resident memory overflowed (repack buffer)");

    // Внутри цикла причина ставится без выхода: после первой add_samples
    // цепочка страниц обязана дойти до finish_and_publish.
    codec::SamplePacker packer = make_packer(mem, sd);
    PcmCursor cur;
    bool ok = true;
    while (ok && cur.written < sd.source_length_samples) {
        ok = pack_pcm_chunk(r, sd, cur, packer, scratch, reason_out);
    }
    // !ok: пропускается только этот сэмпл, он остаётся нерезидентным, файл
    // грузится дальше.
    memory::scratch_leave(mem.scratch, memory::Scratch::SampleRepack);
    return codec::finish_and_publish(packer, ok, mem.psram, mem.sample_cache, sample_index, reason_out);
}

bool load_sample_pcm(io::ByteSource src, memory::TrackMemory& mem, const model::Song& song, uint16_t sample_index, const char** reason_out) {
    if (sample_index >= song.sample_count) {
        if (reason_out) *reason_out = "sample number outside the song";
        return false;
    }
    BinaryReader r(src);
    return pack_file_pcm(mem, r, song.samples[sample_index], sample_index, reason_out);
}

void load_all_sample_pcm(io::ByteSource src, memory::TrackMemory& mem, const model::Song& song) {
    for (uint32_t i = 0; i < song.sample_count; ++i) {
        const model::SampleDescriptor& sd = song.samples[i];
        if (!model::sample_is_resident(sd)) continue;
        // Свой reader на сэмпл: обрыв одного сэмпла не гасит остальные.
        BinaryReader r(src);
        const char* reason = nullptr;
        if (!pack_file_pcm(mem, r, sd, static_cast<uint16_t>(i), &reason)) {
            note_sample_failed(static_cast<uint16_t>(i), reason);
        }
    }
}

} // namespace soundsinth::tracker
