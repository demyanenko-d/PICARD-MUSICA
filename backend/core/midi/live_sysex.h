// SPDX-License-Identifier: MIT
#pragma once

// SysEx живого потока: ударность каналов и общая громкость.
//
// В очередь идут служебные события: песню меняет только читатель очереди, и
// смена ударности приходит в порядке с нотами.

#include <cstdint>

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
        for (uint32_t c = 0; c < 16; ++c) {
            drums_[c] = (c == 9);
        }
        drum_changes_   = 0;
        volume_changes_ = 0;
        effect_changes_ = 0;
    }

    // Тело сообщения (без F0 и F7); len - полная длина, даже если сохранено
    // меньше.
    void apply(const uint8_t* body, uint32_t len, uint32_t at_ms, LiveStream& stream) {
        bool next[16];
        for (uint32_t c = 0; c < 16; ++c) {
            next[c] = drums_[c];
        }
        midi::sysex_drum_channels(body, len, next);
        for (uint8_t c = 0; c < 16; ++c) {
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
        uint8_t fx_param = 0, fx_value = 0;
        if (midi::sysex_effect_param(body, len, fx_param, fx_value)) {
            stream.push(at_ms, midi::kEffectParamStatus, fx_param, fx_value);
            ++effect_changes_;
        }
    }

    bool drum_channel(uint8_t channel) const { return channel < 16 && drums_[channel]; }
    uint32_t drum_changes() const { return drum_changes_; }
    uint32_t volume_changes() const { return volume_changes_; }
    uint32_t effect_changes() const { return effect_changes_; }

private:
    bool drums_[16]          = {};
    uint32_t drum_changes_   = 0;
    uint32_t volume_changes_ = 0;
    uint32_t effect_changes_ = 0;
};

} // namespace soundsinth::midi
