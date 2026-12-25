// SPDX-License-Identifier: MIT
#pragma once

// Несжатый PCM сэмпла из файла в резидентные страницы PSRAM - общий путь
// MOD, S3M, XM и несжатых сэмплов IT.

#include <cstdint>

#include "core/codec/sample_pack.h"
#include "core/io/byte_source.h"
#include "core/model/song.h"

namespace soundsinth::tracker {
class BinaryReader;
}
namespace soundsinth::memory {
struct TrackMemory;
}

namespace soundsinth::tracker {

// Причина отказа с числами (формат printf) в общем буфере на
// kLoadReasonBytes: reason_out - const char*, а текст собирается на лету.
// Пока буфер держит причину первого отказа загрузки
// (g_tracker_load_stats.first_failure), возвращается plain без чисел - иначе
// следующий отказ переписал бы первую причину. Писатель один - загрузчик (на
// плате Core1, на ПК однопоточно).
inline constexpr uint32_t kLoadReasonBytes = 192;
const char* load_reason_format(const char* plain, const char* fmt, ...);

// Почему несжатый путь этот сэмпл не берёт; nullptr - берёт.
const char* pcm_refusal(const model::SampleDescriptor& sd);
// Упаковщик под дескриптор: кодек, прореживание, разворот петли.
codec::SamplePacker make_packer(memory::TrackMemory& mem, const model::SampleDescriptor& sd);

// Сколько отсчётов файла упаковано, сумма дельт XM и ADPCM на этом месте и
// таблица приращений ADPCM.
struct PcmCursor {
    uint32_t written = 0;
    int32_t running  = 0;
    int8_t adpcm_table[model::kAdpcmTableBytes]{};
};
// Следующие до 4096 отсчётов с текущей позиции r. scratch - буфер
// SampleRepack. false - обрыв чтения или страницы кончились.
bool pack_pcm_chunk(BinaryReader& r, const model::SampleDescriptor& sd, PcmCursor& cur, codec::SamplePacker& packer, uint8_t* scratch, const char** reason_out);

// Чтение с sd.file_offset кусками по 4096 отсчётов, перевод по sd.encoding
// (Pcm8, Pcm16 - по sd.signed_pcm; XmDelta8, XmDelta16, ModPlugAdpcm4 -
// сумма дельт с нуля), упаковка по дескриптору, публикация в каталоге. Из
// файла читается sd.source_length_samples. false - сэмпл нерезидентен,
// причина в reason_out (может быть nullptr).
bool pack_file_pcm(memory::TrackMemory& mem, BinaryReader& r, const model::SampleDescriptor& sd, uint16_t sample_index, const char** reason_out);

// Страниц на весь сэмпл хватает. Проверка до чтения: иначе отказ читает сэмпл до
// конца страниц, а повтор после вытеснения - заново (по шине это перемотка файла).
inline constexpr char kPsramFull[] = "PSRAM exhausted";
bool resident_pages_fit(const memory::TrackMemory& mem, const model::SampleDescriptor& sd);

// PCM одного сэмпла MOD, S3M или XM в PSRAM с публикацией в каталоге - для
// догрузки после load(metadata_only). Повторный вызов займёт вторую цепочку
// страниц; false - сэмпл остался нерезидентным, трек играет дальше. У IT
// своя it::load_sample_pcm: сжатые сэмплы.
bool load_sample_pcm(io::ByteSource src, memory::TrackMemory& mem, const model::Song& song, uint16_t sample_index, const char** reason_out = nullptr);

// PCM всех резидентных сэмплов песни, свой reader на сэмпл: обрыв одного не
// гасит остальные, отказ - в g_tracker_load_stats. S3M и XM.
void load_all_sample_pcm(io::ByteSource src, memory::TrackMemory& mem, const model::Song& song);

} // namespace soundsinth::tracker
