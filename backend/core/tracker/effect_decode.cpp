// SPDX-License-Identifier: MIT
#include "core/tracker/effect_decode.h"

#include "core/model/instrument.h"
#include "core/tracker/load_stats.h"

namespace soundsinth::tracker {

namespace {

using model::Effect;
using model::SlideRate;

// Буквы 'A'..'Z'; 'S' - семья Sxx ниже.
constexpr Effect kSt3Letters[26] = {
    Effect::SetSpeed,           // A
    Effect::PositionJump,       // B
    Effect::PatternBreak,       // C
    Effect::VolumeSlide,        // D
    Effect::PortaDown,          // E
    Effect::PortaUp,            // F
    Effect::TonePorta,          // G
    Effect::Vibrato,            // H
    Effect::Tremor,             // I
    Effect::Arpeggio,           // J
    Effect::VibratoVolSlide,    // K
    Effect::TonePortaVolSlide,  // L
    Effect::SetChannelVolume,   // M
    Effect::ChannelVolumeSlide, // N
    Effect::SampleOffset,       // O
    Effect::PanningSlide,       // P
    Effect::Retrigger,          // Q
    Effect::Tremolo,            // R
    Effect::None,               // S
    Effect::SetTempo,           // T
    Effect::FineVibrato,        // U
    Effect::SetGlobalVolume,    // V
    Effect::GlobalVolumeSlide,  // W
    Effect::SetPanning,         // X
    Effect::Panbrello,          // Y
    Effect::SetMidiMacro,       // Z
};

// Sxy по x; S0x и S7x не разбираются.
constexpr Effect kSt3Sxx[16] = {
    Effect::None,                 // S0
    Effect::GlissandoControl,     // S1
    Effect::SetFinetune,          // S2
    Effect::SetVibratoWaveform,   // S3
    Effect::SetTremoloWaveform,   // S4
    Effect::SetPanbrelloWaveform, // S5
    Effect::FinePatternDelay,     // S6
    Effect::None,                 // S7
    Effect::SetPanning4Bit,       // S8
    Effect::SoundControl,         // S9
    Effect::HighOffset,           // SA
    Effect::PatternLoop,          // SB
    Effect::NoteCut,              // SC
    Effect::NoteDelay,            // SD
    Effect::PatternDelay,         // SE
    Effect::SetActiveMidiMacro,   // SF
};

// 1xx..Bxx; 0xx - арпеджио при ненулевом параметре.
constexpr Effect kProtrackerDigits[12] = {
    Effect::Arpeggio,          // 0
    Effect::PortaUp,           // 1
    Effect::PortaDown,         // 2
    Effect::TonePorta,         // 3
    Effect::Vibrato,           // 4
    Effect::TonePortaVolSlide, // 5
    Effect::VibratoVolSlide,   // 6
    Effect::Tremolo,           // 7
    Effect::SetPanning,        // 8
    Effect::SampleOffset,      // 9
    Effect::VolumeSlide,       // A
    Effect::PositionJump,      // B
};

struct SubEffect {
    Effect type;
    SlideRate rate;
};

// Exy по x. E8x - панорама, как S8x (FT2 его не знает, у OpenMPT общий
// путь); EFx (Invert Loop) не разбирается.
constexpr SubEffect kProtrackerExx[16] = {
    {Effect::SetFilter, SlideRate::PerTick},          // E0
    {Effect::PortaUp, SlideRate::Fine},               // E1
    {Effect::PortaDown, SlideRate::Fine},             // E2
    {Effect::GlissandoControl, SlideRate::PerTick},   // E3
    {Effect::SetVibratoWaveform, SlideRate::PerTick}, // E4
    {Effect::SetFinetune, SlideRate::PerTick},        // E5
    {Effect::PatternLoop, SlideRate::PerTick},        // E6
    {Effect::SetTremoloWaveform, SlideRate::PerTick}, // E7
    {Effect::SetPanning4Bit, SlideRate::PerTick},     // E8
    {Effect::Retrigger, SlideRate::PerTick},          // E9
    {Effect::VolumeSlide, SlideRate::Fine},           // EA - вверх, параметр в старший нибл
    {Effect::VolumeSlide, SlideRate::Fine},           // EB
    {Effect::NoteCut, SlideRate::PerTick},            // EC
    {Effect::NoteDelay, SlideRate::PerTick},          // ED
    {Effect::PatternDelay, SlideRate::PerTick},       // EE
    {Effect::None, SlideRate::PerTick},               // EF
};

} // namespace

void decode_st3_effect(uint8_t command, uint8_t param, model::EffectCommand& out) {
    if (command == 0) return;
    if (command > 26) {
        ++g_tracker_load_stats.effect_cells_dropped;
        return;
    }
    Effect type = kSt3Letters[command - 1];
    if (command == 'S' - '@') {
        type  = kSt3Sxx[param >> 4];
        param = param & 0x0fu;
    }
    if (type == Effect::None) {
        ++g_tracker_load_stats.effect_cells_dropped;
        return;
    }
    out.type  = type;
    out.param = param;
}

void decode_protracker_effect(uint8_t command, uint8_t param, model::EffectCommand& out) {
    if (command < 0xc) {
        if (command == 0 && param == 0) return;
        out.type  = kProtrackerDigits[command];
        out.param = param;
        return;
    }
    if (command == 0xc) {
        out.type  = Effect::SetVolume;
        out.param = (param > model::kVolumeMax) ? model::kVolumeMax : param;
        return;
    }
    // 0xe
    const uint8_t sub   = param >> 4;
    const SubEffect sfx = kProtrackerExx[sub];
    if (sfx.type == Effect::None) {
        ++g_tracker_load_stats.effect_cells_dropped;
        return;
    }
    out.type  = sfx.type;
    out.rate  = sfx.rate;
    out.param = (sub == 0xa) ? static_cast<uint8_t>((param & 0x0fu) << 4) : (param & 0x0fu);
}

} // namespace soundsinth::tracker
