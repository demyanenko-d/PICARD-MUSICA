// SPDX-License-Identifier: MIT
#pragma once

// Несжатый PCM сэмпла из файла в резидентные страницы PSRAM - общий путь
// MOD, S3M, XM и несжатых сэмплов IT.

#include <cstdint>

#include "util/service.h"

#include "core/model/instrument.h"

namespace soundsinth::tracker {
class BinaryReader;
}
namespace soundsinth::memory {
struct TrackMemory;
}

namespace soundsinth::tracker {

// Буфер под причину с числами: reason_out - const char*, а текст
// собирается на лету. Писатель один - загрузчик (на плате Core1, на ПК
// однопоточно).
inline constexpr uint32_t kLoadReasonBytes = 192;
char* load_reason_buffer();

// Обслуживание цикла Core1 (шина, эмулятор карты) раз на кусок в 4096
// отсчётов: без него перекодировка большого сэмпла держит Core1 до 4.5 с.
// nullptr - обслуживать нечем (ПК).
void pack_file_pcm_set_service(util::ServiceFn fn, void* user);

// Чтение с sd.file_offset кусками по 4096 отсчётов, перевод по sd.encoding
// (Pcm8, Pcm16 - по sd.signed_pcm; XmDelta8, XmDelta16 - сумма дельт с
// нуля), упаковка по дескриптору, публикация в каталоге. Из файла читается
// sd.source_length_samples. false - сэмпл нерезидентен, причина в
// reason_out (может быть nullptr).
bool pack_file_pcm(memory::TrackMemory& mem, BinaryReader& r, const model::SampleDescriptor& sd, uint16_t sample_index, const char** reason_out);

// Страниц на весь сэмпл хватает. Проверка до чтения: иначе отказ читает сэмпл до
// конца страниц, а повтор после вытеснения - заново (по шине это перемотка файла).
inline constexpr char kPsramFull[] = "PSRAM exhausted";
bool resident_pages_fit(const memory::TrackMemory& mem, const model::SampleDescriptor& sd);

} // namespace soundsinth::tracker
