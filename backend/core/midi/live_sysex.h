// SPDX-License-Identifier: MIT
#pragma once

// SysEx живого потока - событиями в очередь: песню меняет только её читатель,
// и смена ударности приходит в порядке с нотами.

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
    void begin() {
        drum_changes_   = 0;
        volume_changes_ = 0;
        effect_changes_ = 0;
        part_changes_   = 0;
        reset_changes_  = 0;
    }

    // Тело сообщения (без F0 и F7); len - полная длина, даже если сохранено
    // меньше. Во флеше: зовётся из горячего разбора потока, а SysEx редок.
    SOUNDSINTH_NOINLINE void apply(const uint8_t* body, uint32_t len, uint32_t at_ms, LiveStream& stream) {
        midi::SysexEvent ev[midi::kMaxSysexEvents];
        const uint32_t n = midi::sysex_events(body, len, ev);
        for (uint32_t i = 0; i < n; ++i) {
            stream.push(at_ms, ev[i].status, ev[i].d1, ev[i].d2);
            ++counter(ev[i].status);
        }
    }

    uint32_t drum_changes() const { return drum_changes_; }
    uint32_t volume_changes() const { return volume_changes_; }
    uint32_t effect_changes() const { return effect_changes_; }
    uint32_t part_changes() const { return part_changes_; }
    uint32_t reset_changes() const { return reset_changes_; }

private:
    uint32_t& counter(uint8_t status) {
        switch (status) {
            case midi::kResetStatus:
                return reset_changes_;
            case midi::kDrumChannelStatus:
                return drum_changes_;
            case midi::kMasterVolumeStatus:
                return volume_changes_;
            case midi::kEffectParamStatus:
                return effect_changes_;
            default:
                return part_changes_;
        }
    }

    uint32_t drum_changes_   = 0;
    uint32_t volume_changes_ = 0;
    uint32_t effect_changes_ = 0;
    uint32_t part_changes_   = 0;
    uint32_t reset_changes_  = 0;
};

} // namespace soundsinth::midi
