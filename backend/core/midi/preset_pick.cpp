// SPDX-License-Identifier: MIT
#include "core/midi/preset_pick.h"

namespace soundsinth::midi {
namespace {

// Эффект XG (банк 64) и ближайшая вариация GS.
struct SfxAlias {
    uint8_t xg;
    PresetRef gs;
};
constexpr SfxAlias kSfx[] = {
    {0, {1, 120}},   // Cutting Noise
    {1, {1, 120}},   // Cutting Noise 2
    {3, {2, 120}},   // String Slap
    {16, {1, 121}},  // Flute Key Click
    {32, {1, 122}},  // Shower - Rain
    {33, {2, 122}},  // Thunder
    {34, {3, 122}},  // Wind
    {35, {4, 122}},  // Stream
    {36, {5, 122}},  // Bubble
    {37, {8, 31}},   // Feed - Guitar Feedback
    {48, {1, 123}},  // Dog
    {49, {2, 123}},  // Horse
    {50, {0, 123}},  // Bird 2 - Birds; у банков пекаря пресет 64:50 свой
    {51, {1, 123}},  // Kitty - Dog
    {52, {1, 123}},  // Growl - Dog
    {53, {2, 126}},  // Haunted - Scream
    {54, {2, 126}},  // Ghost - Scream
    {55, {1, 126}},  // Maou - Laugh
    {64, {0, 124}},  // Phone Dial - Telephone 1
    {65, {2, 124}},  // Door Squeak
    {66, {3, 124}},  // Door Slam
    {67, {4, 124}},  // Scratch Cut
    {68, {4, 124}},  // Scratch Split
    {69, {5, 124}},  // Wind Chime
    {70, {1, 124}},  // Telephone 2
    {80, {1, 125}},  // Car Engine
    {81, {2, 125}},  // Tire Squeal - Car Stop
    {82, {3, 125}},  // Car Passing
    {83, {4, 125}},  // Car Crash
    {84, {5, 125}},  // Siren
    {85, {6, 125}},  // Train
    {86, {7, 125}},  // Jet Plane
    {87, {8, 125}},  // Starship
    {88, {9, 125}},  // Burst
    {89, {6, 125}},  // Roller Coaster - Train
    {90, {5, 122}},  // Submarine - Bubble
    {96, {1, 126}},  // Laugh
    {97, {2, 126}},  // Scream
    {98, {3, 126}},  // Punch
    {99, {4, 126}},  // Heartbeat
    {100, {5, 126}}, // Footsteps
    {101, {0, 126}}, // Applause
    {112, {1, 127}}, // Machine Gun
    {113, {2, 127}}, // Laser Gun
    {114, {3, 127}}, // Explosion
    {115, {3, 127}}, // Firework - Explosion
};

// Клавиши набора эффектов XG: первая - эффект 0 (у второго набора - 64).
constexpr uint32_t kSfxKitFirstKey = 36;
constexpr uint32_t kSfxKitEffects  = 64;
constexpr uint8_t kMiddleC         = 60;

bool has_own(const bank::Bank& b, uint8_t bank, uint8_t program) {
    return !bank::preset_is_fallback(bank::bank_preset(b, bank, program));
}

// Эффект XG из банка 64: свой пресет или вариация GS. false - такого нет.
bool pick_effect(const bank::Bank& b, uint8_t effect, PresetRef& out) {
    if (has_own(b, kXgSfxBank, effect)) {
        out = {kXgSfxBank, effect};
        return true;
    }
    for (const SfxAlias& a : kSfx) {
        if (a.xg != effect) continue;
        out = a.gs;
        return true;
    }
    return false;
}

} // namespace

PresetRef pick_preset(const bank::Bank& b, const ProgramChoice& c, bool drum, ResetKind mode, uint8_t& key) {
    if (drum) return {bank::kDrumBank, c.program};
    PresetRef effect{};
    if (bank_is_drums(c, mode)) {
        if (c.bank != kXgSfxKitBank) return {bank::kDrumBank, c.program};
        if (has_own(b, c.bank, c.program)) return {c.bank, c.program};
        const uint32_t n = key - kSfxKitFirstKey;
        if (c.program > 1 || key < kSfxKitFirstKey || n >= kSfxKitEffects || !pick_effect(b, static_cast<uint8_t>(n + c.program * kSfxKitEffects), effect)) {
            return {bank::kDrumBank, kGsSfxKitNumber};
        }
        key = kMiddleC;
        return effect;
    }
    // Банк 64 - эффекты и без сброса XG: файлы XG часто его лишены. У GS такой
    // вариации нет.
    if (c.bank == kXgSfxBank) {
        if (mode == ResetKind::Gs) return {0, c.program};
        if (pick_effect(b, c.program, effect)) return effect;
    }
    return {c.bank, c.program};
}

} // namespace soundsinth::midi
