// SPDX-License-Identifier: MIT
#pragma once

// Журнал VGM модуля: запись команд, тег GD3, заголовок и плеер. Общее у
// перевода модулей в журнал целиком (chiptune_track.cpp) и эмулируемых
// машин с подачей по ходу игры (chiptune_emu.cpp); только для каталога
// chiptune.

#include <atomic>
#include <cstdint>

#include "platform/compiler.h"
#include "core/chiptune/chiptune_track.h"
#include "core/memory/track_memory.h"
#include "core/vgm/vgm.h"
#include "core/vgm/vgm_format.h"
#include "core/vgm/vgm_track.h"

namespace soundsinth::chiptune::detail {

constexpr uint32_t kFadeSeconds = vgm::kFadeFrames / vgm::kRate;
constexpr uint32_t kMaxSeconds  = 30u * 60u; // длиннее модуль в журнал не пишется
constexpr uint32_t kLogHeader   = 0x100;
// Отсчётов журнала до начала игры, когда он дописывается по ходу.
constexpr uint32_t kStartSamples = 3u * vgm::kRate;
// Длина названия и автора: как у SAP и SNDH.
constexpr uint32_t kTextBytes = 72;
// Разряд 31 частоты бипера и DMA STE: чип показывается, только когда
// зазвучал (ChipSpec::standby).
constexpr uint32_t kStandby    = vgm::fmt::kClockBit31;
constexpr uint32_t kSaaClockHz = 8000000; // SAM Coupe

constexpr uint32_t kWaitMaxBytes = 3;

// Команда паузы n отсчётов (1..65535) в b; число байт. До 16 отсчётов -
// короткой формой одним байтом.
SOUNDSINTH_ALWAYS_INLINE uint32_t encode_wait(uint8_t* b, uint32_t n) {
    using namespace vgm::fmt;
    if (n == kWait50Samples || n == kWait60Samples) {
        b[0] = n == kWait50Samples ? kCmdWait50 : kCmdWait60;
        return 1;
    }
    if (n <= 16) {
        b[0] = static_cast<uint8_t>(kCmdWaitShort - 1u + n);
        return 1;
    }
    b[0] = kCmdWait;
    b[1] = static_cast<uint8_t>(n);
    b[2] = static_cast<uint8_t>(n >> 8);
    return 3;
}

// Журнал или только его длина (out == nullptr).
struct Writer {
    uint8_t* out = nullptr;
    uint32_t at  = 0;
    uint32_t cap = 0; // за cap не пишется, at растёт дальше: переполнение видно
    void put(uint8_t b) {
        if (at < cap) out[at] = b;
        ++at;
    }
    void put3(uint8_t a, uint8_t b, uint8_t c) {
        put(a);
        put(b);
        put(c);
    }
    // Пауза n отсчётов 44100 Гц.
    void wait(uint32_t n) {
        if (n == 0) return;
        uint8_t b[kWaitMaxBytes];
        const uint32_t k = encode_wait(b, n);
        for (uint32_t i = 0; i < k; ++i) {
            put(b[i]);
        }
    }
    void le32(uint32_t pos, uint32_t v) {
        for (uint32_t i = 0; i < 4; ++i) {
            out[pos + i] = static_cast<uint8_t>(v >> (8 * i));
        }
    }
};

// Тег GD3: название, система, автор; остальные поля пустые.
void gd3(Writer& w, const char* title, const char* system, const char* author);
// Строка в out не длиннее cap - 1.
void copy_text(char* out, uint32_t cap, const char* text);
// Отказ загрузки: причина в *error.
bool fail(const char** error, const char* why);
// Общие поля заголовка VGM. Длина файла (0x04) - только у журнала целиком:
// у подачи конца нет.
void vgm_header(Writer& w, uint32_t gd3_at, uint32_t data_at, uint32_t samples, uint32_t rate, bool whole);
// Плеер журнала в постоянной памяти трека: feed.self == nullptr - журнал
// целиком, иначе подача кусками в буфер cap байт. ready - журнал дописывается:
// готово *ready байт из bytes. nullptr - плеер в out.player, иначе причина отказа.
// ram - память чипов (Player::ram_need), выделенная до заморозки данных трека.
const char* make_player(Track& out, uint8_t* log, uint32_t bytes, uint32_t cap, const vgm::Feed& feed, uint8_t layout, memory::TrackMemory& mem, uint8_t* ram,
                        size_t ram_bytes, const std::atomic<uint32_t>* ready = nullptr);

} // namespace soundsinth::chiptune::detail
