// SPDX-License-Identifier: MIT
#include "core/midi/midi_sysex.h"

#include "core/model/effect.h"

namespace soundsinth::midi {

void sysex_drum_channels(const uint8_t* s, uint32_t len, bool* drum_channel) {
    if (len >= 4 && s[0] == kUniversalNonRt && s[2] == 0x09 && (s[3] == 0x01 || s[3] == 0x03)) {
        gm_drum_default(drum_channel);
        return;
    }
    if (is_gs_dt1(s, len)) {
        if (s[4] == 0x40 && s[5] == 0x00 && s[6] == 0x7f) {
            gm_drum_default(drum_channel);
            return;
        }
        if ((s[5] & 0xf0u) == 0x10 && s[6] == 0x15) {
            const uint8_t n  = static_cast<uint8_t>(s[5] & 0x0fu);
            const uint8_t ch = n == 0 ? kDrumChannel : (n <= 9 ? static_cast<uint8_t>(n - 1) : n);
            if (ch < kChannels) drum_channel[ch] = s[7] != 0;
        }
        return;
    }
    if (is_xg_param(s, len)) {
        if (s[3] == 0x00 && s[4] == 0x00 && s[5] == 0x7e) {
            gm_drum_default(drum_channel);
            return;
        }
        if (s[3] == 0x08 && s[5] == 0x07 && s[4] < kChannels) drum_channel[s[4]] = s[6] != 0;
    }
}

bool sysex_master_volume(const uint8_t* s, uint32_t len, uint8_t& vol) {
    if (is_gs_dt1(s, len) && s[4] == 0x40 && s[5] == 0x00 && s[6] == 0x04) {
        vol = static_cast<uint8_t>(s[7] & 0x7fu);
        return true;
    }
    if (len >= 6 && s[0] == kUniversalRt && s[2] == 0x04 && s[3] == 0x01) {
        vol = static_cast<uint8_t>(s[5] & 0x7fu);
        return true;
    }
    return false;
}

bool sysex_effect_param(const uint8_t* s, uint32_t len, uint8_t& param, uint8_t& value) {
    constexpr uint8_t kLevel  = static_cast<uint8_t>(model::FxParam::ReverbLevel);
    constexpr uint8_t kTime   = static_cast<uint8_t>(model::FxParam::ReverbTime);
    constexpr uint8_t kChorus = static_cast<uint8_t>(model::FxParam::ChorusLevel);
    if (is_gs_dt1(s, len) && s[4] == 0x40 && s[5] == 0x01) {
        const uint8_t v = static_cast<uint8_t>(s[7] & 0x7fu);
        switch (s[6]) {
            case 0x30: {
                // Room 1..3, Hall 1..2, Plate, Delay, Panning Delay.
                constexpr uint8_t kMacroTime[8] = {32, 40, 48, 64, 72, 56, 48, 48};
                param                           = kTime;
                value                           = kMacroTime[v & 7u];
                return true;
            }
            case 0x33:
                param = kLevel;
                value = v;
                return true;
            case 0x34:
                param = kTime;
                value = v;
                return true;
            case 0x3a:
                param = kChorus;
                value = v;
                return true;
            default:
                return false;
        }
    }
    if (is_xg_param(s, len) && s[3] == 0x02 && s[4] == 0x01) {
        const uint8_t v = static_cast<uint8_t>(s[6] & 0x7fu);
        switch (s[5]) {
            case 0x00:
                if (v == 0) {
                    param = kLevel;
                    value = 0;
                    return true;
                }
                param = kTime;
                // Hall, Room, Stage, Plate; 10..13 - White Room, Tunnel, Canyon, Basement.
                switch (v) {
                    case 0x02:
                        value = 40;
                        break;
                    case 0x03:
                    case 0x04:
                        value = 56;
                        break;
                    case 0x10:
                        value = 36;
                        break;
                    case 0x11:
                        value = 96;
                        break;
                    case 0x12:
                        value = 110;
                        break;
                    case 0x13:
                        value = 44;
                        break;
                    default:
                        value = 64;
                        break;
                }
                return true;
            case 0x0c:
                param = kLevel;
                value = v;
                return true;
            case 0x20:
                if (v != 0) return false;
                param = kChorus;
                value = 0;
                return true;
            case 0x2c:
                param = kChorus;
                value = v;
                return true;
            default:
                return false;
        }
    }
    return false;
}

} // namespace soundsinth::midi
