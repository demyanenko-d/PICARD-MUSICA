// SPDX-License-Identifier: MIT
#pragma once

// Выбор резидентного кодека сэмпла, общий для S3M/IT/XM. MOD не нужен:
// сэмпл всегда 8 бит, длина - u16 слов (до 128 КБ), до порога
// прореживания не дотягивает.

#include <cstdint>

#include "core/codec/dpcm8.h"
#include "core/model/instrument.h"

namespace soundsinth::codec {

inline constexpr uint32_t kForceDownsampleSizeThresholdBytes = 1u * 1024u * 1024u; // 1 МБ, по размеру после кодирования
inline constexpr uint32_t kForceDownsampleRateThresholdHz    = 20000; // не трогать и так низкочастотные Amiga-сэмплы

struct ResidentEncodingDecision {
    model::ResidentEncoding mode;
    bool decimate; // сэмпл прореживается 2:1 при упаковке
};

// is16bit задаёт базовый кодек (Raw8/Dpcm8); length_samples/c5_speed -
// исходные значения из заголовка файла. decimate решается по размеру
// базового кодека до прореживания: "если закодировать как есть, выйдет
// больше 1 МБ".
//
// allow_raw16 - решение на весь трек, от порядка сэмплов не зависит.
ResidentEncodingDecision decide_resident_encoding(bool is16bit, uint32_t length_samples, uint32_t c5_speed, bool allow_raw16);

} // namespace soundsinth::codec
