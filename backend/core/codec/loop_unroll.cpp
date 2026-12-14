// SPDX-License-Identifier: MIT
#include "core/codec/loop_unroll.h"

#include "core/codec/dpcm8.h"
#include "core/codec/resident_encoding_policy.h"
#include "core/memory/psram_store.h"

namespace soundsinth::codec {

namespace {

// Длина после прореживания 2:1.
uint32_t decimated_length(uint32_t n) {
    return (n + 1) / 2;
}

// Байты отсчётов и контрольных точек Dpcm8 - по отдельности: у них свои
// цепочки страниц.
uint32_t data_bytes(model::ResidentEncoding e, uint32_t length_samples) {
    return length_samples * model::resident_bytes_per_sample(e);
}
uint32_t checkpoint_bytes(model::ResidentEncoding e, uint32_t length_samples) {
    if (e != model::ResidentEncoding::Dpcm8) return 0;
    return dpcm8::checkpoint_count(length_samples) * static_cast<uint32_t>(sizeof(dpcm8::Dpcm8Checkpoint));
}

bool can_unroll(const model::SampleDescriptor& sd) {
    return model::sample_is_resident(sd) && sd.loop_enabled && sd.loop_bidirectional && sd.loop_unroll == model::LoopUnroll::None &&
           sd.loop_start + 2u < sd.loop_end && sd.loop_end <= sd.length_samples;
}

} // namespace

uint32_t resident_pages(model::ResidentEncoding e, uint32_t length_samples) {
    return memory::psram_pages_for(data_bytes(e, length_samples)) + memory::psram_pages_for(checkpoint_bytes(e, length_samples));
}

ResidentEncodingDecision decide_resident_encoding(bool is16bit, uint32_t length_samples, uint32_t c5_speed, bool allow_raw16) {
    // 16 бит и место есть: хранить как есть, без потерь и без распаковки на
    // каждый выходной отсчёт. Прореживание не нужно: оно ради размера, а
    // размер проверен.
    if (is16bit && allow_raw16) return ResidentEncodingDecision{model::ResidentEncoding::Raw16, false};
    const model::ResidentEncoding mode = is16bit ? model::ResidentEncoding::Dpcm8 : model::ResidentEncoding::Raw8;
    const uint32_t base_bytes          = data_bytes(mode, length_samples) + checkpoint_bytes(mode, length_samples);
    const bool decimate                = base_bytes > kForceDownsampleSizeThresholdBytes && c5_speed > kForceDownsampleRateThresholdHz;
    return ResidentEncodingDecision{mode, decimate};
}

bool choose_resident_encoding(model::Song& song, uint32_t free_pages) {
    // Сколько займут резидентные, если все 16-битные взять Raw16.
    constexpr bool kTryRaw16 = true;
    uint32_t need            = 0;
    for (uint16_t i = 0; i < song.sample_count; ++i) {
        const model::SampleDescriptor& sd = song.samples[i];
        if (!model::sample_is_resident(sd)) continue;
        const ResidentEncodingDecision d  = decide_resident_encoding(sample_is_16bit(sd.encoding), sd.source_length_samples, sd.c5_speed, kTryRaw16);
        need                             += resident_pages(d.mode, d.decimate ? decimated_length(sd.source_length_samples) : sd.source_length_samples);
    }
    const bool allow_raw16 = need <= free_pages;
    // Кодек пишется всем непустым, и нерезидентным (стерео, неподдержанный
    // кодек) тоже: их PCM не грузится, а прореживание ужимает длину, петлю и
    // c5_speed вдвое вместе - время до конца сэмпла то же.
    for (uint16_t i = 0; i < song.sample_count; ++i) {
        model::SampleDescriptor& sd = song.samples[i];
        if (sd.length_samples == 0) continue;
        const ResidentEncodingDecision d = decide_resident_encoding(sample_is_16bit(sd.encoding), sd.source_length_samples, sd.c5_speed, allow_raw16);
        sd.resident_encoding             = d.mode;
        if (d.decimate) {
            sd.decimated      = true;
            sd.length_samples = decimated_length(sd.source_length_samples);
            sd.c5_speed       = sd.c5_speed / 2;
            sd.loop_start     = sd.loop_start / 2;
            sd.loop_end       = sd.loop_end / 2;
            if (sd.sus_loop) {
                if (model::Song::SusRelease* rel = song.sus_release_find(i)) {
                    rel->loop_start /= 2;
                    rel->loop_end   /= 2;
                }
            }
        }
    }
    return allow_raw16;
}

uint16_t unroll_pingpong_loops(model::Song& song, uint32_t free_pages, model::LoopUnroll mode) {
    if (mode == model::LoopUnroll::None) return 0;

    uint32_t need = 0;
    for (uint16_t i = 0; i < song.sample_count; ++i) {
        const model::SampleDescriptor& sd = song.samples[i];
        if (model::sample_is_resident(sd)) need += resident_pages(sd.resident_encoding, sd.length_samples);
    }
    if (need >= free_pages) return 0;
    uint32_t budget = free_pages - need;

    // Короткие первыми: у них слышнее всего и период (L против 2L), и
    // стоят они меньше. Выбор минимума за проход - сэмплов не больше
    // нескольких сотен, памяти под сортировку не нужно.
    uint16_t done = 0;
    for (;;) {
        uint16_t best = song.sample_count;
        for (uint16_t i = 0; i < song.sample_count; ++i) {
            const model::SampleDescriptor& sd = song.samples[i];
            if (!can_unroll(sd)) continue;
            if (best == song.sample_count || model::loop_length(sd) < model::loop_length(song.samples[best])) {
                best = i;
            }
        }
        if (best == song.sample_count) break;

        model::SampleDescriptor& sd = song.samples[best];
        const uint32_t extra        = model::loop_unroll_extra(mode, model::loop_length(sd));
        const uint32_t more         = resident_pages(sd.resident_encoding, sd.length_samples + extra) - resident_pages(sd.resident_encoding, sd.length_samples);
        if (more > budget) break; // остальные петли длиннее
        budget         -= more;
        sd.loop_unroll  = mode;
        // Разворот петли удержания вставляет extra отсчётов в середину
        // сэмпла (хвост упаковщик пишет следом): обычная петля за ней
        // сдвигается. Петля, начавшаяся раньше конца удержания, не
        // двигается (пересечение областей - не по формату).
        if (sd.sus_loop) {
            if (model::Song::SusRelease* rel = song.sus_release_find(best)) {
                if (rel->loop_start >= sd.loop_end) {
                    rel->loop_start += extra;
                    rel->loop_end   += extra;
                }
            }
        }
        sd.loop_end       += extra;
        sd.length_samples += extra;
        ++done;
    }
    return done;
}

} // namespace soundsinth::codec
