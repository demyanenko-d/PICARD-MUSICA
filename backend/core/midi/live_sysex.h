// SPDX-License-Identifier: MIT
#pragma once

// SysEx живого потока: ударность каналов и общая громкость.
//
// В очередь идут служебные события: песню меняет только читатель очереди, и
// смена ударности приходит в порядке с нотами.

#include <cstdint>

#include "platform/compiler.h"

#include "core/midi/midi_convert.h"
#include "core/midi/midi_sysex.h"
#include "core/midi/ay_midi.h"
#include "core/midi/live_stream.h"

namespace soundsinth::midi {

static_assert(kSysexKeep >= midi::kSysexPrefix, "SysEx parsing needs more body bytes than the stream holds");

class SysexTracker {
public:
    // Умолчание GM: ударный только десятый канал - с него же начинает живая
    // песня, поэтому в очередь пойдёт лишь то, что объявит поток.
    void begin() {
        midi::gm_drum_default(drums_);
        drum_changes_   = 0;
        volume_changes_ = 0;
        effect_changes_ = 0;
        reset_changes_  = 0;
    }

    // Тело сообщения (без F0 и F7); len - полная длина, даже если сохранено
    // меньше. Во флеше: зовётся из горячего разбора потока, а SysEx редок.
    SOUNDSINTH_NOINLINE void apply(const uint8_t* body, uint32_t len, uint32_t at_ms, LiveStream& stream) {
        bool next[midi::kChannels];
        for (uint32_t c = 0; c < midi::kChannels; ++c) {
            next[c] = drums_[c];
        }
        // Сброс - до ударных: он возвращает каналы к умолчанию, ударность
        // объявляют события ниже.
        if (midi::sysex_is_reset(body, len)) {
            stream.push(at_ms, midi::kResetStatus, 0, 0);
            ++reset_changes_;
        }
        midi::sysex_drum_channels(body, len, next);
        for (uint8_t c = 0; c < midi::kChannels; ++c) {
            if (next[c] == drums_[c]) continue;
            drums_[c] = next[c];
            stream.push(at_ms, midi::kDrumChannelStatus, c, next[c] ? 1u : 0u);
            ++drum_changes_;
        }
        uint8_t vol = 0;
        if (midi::sysex_master_volume(body, len, vol)) {
            stream.push(at_ms, midi::kMasterVolumeStatus, vol, 0);
            ++volume_changes_;
        }
        uint8_t fx_param = 0;
        uint8_t fx_value = 0;
        if (midi::sysex_effect_param(body, len, fx_param, fx_value)) {
            stream.push(at_ms, midi::kEffectParamStatus, fx_param, fx_value);
            ++effect_changes_;
        }
    }

    bool drum_channel(uint8_t channel) const { return channel < midi::kChannels && drums_[channel]; }
    uint32_t drum_changes() const { return drum_changes_; }
    uint32_t volume_changes() const { return volume_changes_; }
    uint32_t effect_changes() const { return effect_changes_; }
    uint32_t reset_changes() const { return reset_changes_; }

private:
    bool drums_[midi::kChannels] = {};
    uint32_t drum_changes_       = 0;
    uint32_t volume_changes_     = 0;
    uint32_t effect_changes_     = 0;
    uint32_t reset_changes_      = 0;
};

} // namespace soundsinth::midi
