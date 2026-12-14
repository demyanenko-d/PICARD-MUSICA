// SPDX-License-Identifier: MIT
#pragma once

// Распаковка deflate (RFC 1951) из памяти в память и разбор обёртки gzip
// (RFC 1952). Окном служит сам выход: отдельных 32 КБ не нужно. Коды
// Хаффмана читаются по разряду - таблиц быстрого поиска нет, рабочая память
// - InflateWork, её даёт вызывающий.

#include <cstddef>
#include <cstdint>

#include "util/service.h"

namespace util {

// Алфавиты deflate: литералы и длины (0..287), расстояния (0..29).
inline constexpr uint32_t kInflateLitCodes  = 288;
inline constexpr uint32_t kInflateDistCodes = 30;

// Символы двух кодов блока по порядку кодов и длины кодов при их чтении.
struct InflateWork {
    uint16_t lit_symbol[kInflateLitCodes];
    uint16_t dist_symbol[kInflateDistCodes];
    uint8_t lengths[kInflateLitCodes + kInflateDistCodes];
};

// Фаза разбора потока.
enum class InflatePhase : uint8_t { Header, Codes, Stored, Done, Bad };

// Канонический код: сколько символов каждой длины; символы - в InflateWork.
struct InflateCode {
    uint16_t count[16];
    uint16_t* symbol;
};

// Распаковка по частям: вход дописывается между вызовами inflate_run на
// том же месте, выход растёт в dst. Состояние - здесь и в InflateWork; оба
// живут до конца потока.
struct Inflater {
    uint8_t* dst         = nullptr;
    size_t cap           = 0;
    size_t out           = 0; // байт выхода готово
    size_t at            = 0; // байт входа разобрано
    uint32_t bits        = 0;
    int nbits            = 0;
    InflatePhase phase   = InflatePhase::Header;
    bool last            = false; // идущий блок - последний
    uint32_t stored_left = 0;
    InflateCode lit{};
    InflateCode dist{};
    InflateWork* work = nullptr;
};

enum class InflateStatus : uint8_t { More, Done, Bad };

void inflater_init(Inflater& z, uint8_t* dst, size_t dst_cap, InflateWork& work);
// Разобрать вход src[0, len): len не меньше, чем в прошлый раз. More - вход
// кончился посреди потока, Done - поток кончился, Bad - поток испорчен или не
// помещается в dst. service (может быть nullptr) - раз в 4096 символов.
InflateStatus inflate_run(Inflater& z, const uint8_t* src, size_t len, ServiceFn service = nullptr, void* user = nullptr);

// Число байт выхода; 0 - поток испорчен, обрезан или не помещается в dst.
// service (может быть nullptr) зовётся раз в 4096 символов: распаковка
// мегабайт идёт секунды.
size_t inflate(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap, InflateWork& work, ServiceFn service = nullptr, void* user = nullptr);

// Файл gzip: где начинается поток deflate и длина распакованного (из хвоста
// файла, по модулю 2^32). false - не gzip.
bool gzip_parse(const uint8_t* src, size_t len, size_t& data_at, uint32_t& out_len);

// Только заголовок gzip, без хвоста: где начинается поток deflate. false -
// не gzip или заголовок длиннее len.
bool gzip_header(const uint8_t* src, size_t len, size_t& data_at);

} // namespace util
