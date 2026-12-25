// SPDX-License-Identifier: MIT
#pragma once

// Загрузчик IT: поля инструмента NNA/DCT/DCA, биты "повтори предыдущее
// значение" на канал в упаковке паттерна, блочное битовое сжатие сэмплов
// (порт ITDecompression из OpenMPT).
//
// Старый формат инструмента (cmwt < 0x200, ITOldInstrument) тоже
// поддерживается: другая раскладка полей, одна огибающая громкости вместо
// трёх.

#include <cstdint>

#include "core/model/song.h"
#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"
#include "core/tracker/pack_file_pcm.h"

namespace soundsinth::tracker::it {

// false - out непригоден, mem сбросить перед следующей попыткой; reason_out -
// причина. metadata_only - без PCM: сэмплы тянет load_sample_pcm() по одному.
bool load(io::ByteSource src, memory::TrackMemory& mem, model::Song& out, const char** reason_out = nullptr, bool metadata_only = false);

bool is_compressed(const model::SampleDescriptor& sd);
// Один сжатый блок сэмпла с текущей позиции r: состояние распаковщика на
// границе блока не нужно. written - отсчётов файла упаковано. scratch -
// буфер SampleRepack. false - сбой источника, битый блок или нет страниц.
bool pack_compressed_block(BinaryReader& r, const model::SampleDescriptor& sd, uint32_t& written, codec::SamplePacker& packer, uint8_t* scratch,
                           const char** reason_out);

// Распаковать PCM одного сэмпла в PSRAM и опубликовать; song и src - от
// этого же загрузчика. Повторный вызов займёт вторую цепочку страниц. false
// - сэмпл нерезидентен (ModPlug-ADPCM, файл обрезан, битый сжатый блок, нет
// места), трек играет дальше; reason_out - причина.
bool load_sample_pcm(io::ByteSource src, memory::TrackMemory& mem, const model::Song& song, uint16_t sample_index, const char** reason_out = nullptr);

} // namespace soundsinth::tracker::it
