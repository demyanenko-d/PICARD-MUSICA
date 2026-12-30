// SPDX-License-Identifier: MIT
#pragma once

// Коды MIDI по спецификации: статусы, мета-события SMF, контроллеры.

#include <cstdint>

namespace soundsinth::midi {

inline constexpr uint32_t kChannels   = 16;
inline constexpr uint32_t kNotes      = 128;
inline constexpr uint8_t kDrumChannel = 9; // десятый канал по GM

// Байт статуса: старший бит, вид в старшей тетраде, канал в младшей.
inline constexpr uint8_t kStatusBit   = 0x80;
inline constexpr uint8_t kDataMask    = 0x7f;
inline constexpr uint8_t kKindMask    = 0xf0;
inline constexpr uint8_t kChannelMask = 0x0f;

inline constexpr uint8_t kStatusNoteOff         = 0x80;
inline constexpr uint8_t kStatusNoteOn          = 0x90;
inline constexpr uint8_t kStatusPolyPressure    = 0xa0;
inline constexpr uint8_t kStatusControl         = 0xb0;
inline constexpr uint8_t kStatusProgram         = 0xc0;
inline constexpr uint8_t kStatusChannelPressure = 0xd0;
inline constexpr uint8_t kStatusPitchBend       = 0xe0;
// Системные: начало SysEx, конец (в SMF и продолжение), мета-событие SMF.
inline constexpr uint8_t kSysex    = 0xf0;
inline constexpr uint8_t kSysexEnd = 0xf7;
inline constexpr uint8_t kMeta     = 0xff;
// В потоке с линии 0xf8..0xff - реальное время, идут в любом месте.
inline constexpr uint8_t kRealTime = 0xf8;

inline constexpr uint8_t kMetaTrackName  = 0x03;
inline constexpr uint8_t kMetaEndOfTrack = 0x2f;
inline constexpr uint8_t kMetaTempo      = 0x51;

// Байтов данных у сообщения канала: у программы и давления канала один.
inline constexpr uint8_t channel_data_bytes(uint8_t status) {
    const uint8_t kind = status & kKindMask;
    return (kind == kStatusProgram || kind == kStatusChannelPressure) ? 1u : 2u;
}

// Номера контроллеров.
namespace cc {
inline constexpr uint8_t kBankSelect     = 0;
inline constexpr uint8_t kModulation     = 1;
inline constexpr uint8_t kPortamentoTime = 5;
inline constexpr uint8_t kDataEntry      = 6;
inline constexpr uint8_t kVolume         = 7;
inline constexpr uint8_t kPan            = 10;
inline constexpr uint8_t kExpression     = 11;
inline constexpr uint8_t kSustain        = 64;
inline constexpr uint8_t kPortamento     = 65;
inline constexpr uint8_t kResonance      = 71;
inline constexpr uint8_t kBrightness     = 74;
inline constexpr uint8_t kReverb         = 91;
inline constexpr uint8_t kChorus         = 93;
inline constexpr uint8_t kVariation      = 94; // посыл в Variation XG, в задержку GS
inline constexpr uint8_t kNrpnLsb        = 98;
inline constexpr uint8_t kNrpnMsb        = 99;
inline constexpr uint8_t kRpnLsb         = 100;
inline constexpr uint8_t kRpnMsb         = 101;
inline constexpr uint8_t kAllSoundOff    = 120;
inline constexpr uint8_t kResetAll       = 121;
inline constexpr uint8_t kAllNotesOff    = 123;
} // namespace cc

} // namespace soundsinth::midi
