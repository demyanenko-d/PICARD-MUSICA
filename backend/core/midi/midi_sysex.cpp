// SPDX-License-Identifier: MIT
#include "core/midi/midi_sysex.h"

#include "core/model/effect.h"

namespace soundsinth::midi {

namespace {

// Блок партии GS - не номер канала: 0 - десятый, 1..9 - первый..девятый.
uint8_t gs_block_channel(uint8_t block) {
    const uint8_t n = static_cast<uint8_t>(block & 0x0fu);
    return n == 0 ? kDrumChannel : (n <= 9 ? static_cast<uint8_t>(n - 1) : n);
}

// Адрес параметра партии у XG и GS и то же сообщение канала.
struct PartParam {
    uint8_t xg;
    uint8_t gs;
    uint8_t cc;
};
constexpr uint8_t kNoAddress  = 0xff;
constexpr PartParam kParams[] = {
    {0x01, kNoAddress, cc::kBankSelect}, {0x0b, 0x19, cc::kVolume},    {0x0e, 0x1c, cc::kPan},        {0x12, 0x21, cc::kChorus},
    {0x13, 0x22, cc::kReverb},           {0x14, 0x2c, cc::kVariation}, {0x18, 0x32, cc::kBrightness}, {0x19, 0x33, cc::kResonance},
};
constexpr uint8_t kXgProgram   = 0x03;
constexpr uint8_t kXgPartMode  = 0x07;
constexpr uint8_t kXgKeyShift  = 0x08;
constexpr uint8_t kGsTone      = 0x00; // банк и программа
constexpr uint8_t kGsForRhythm = 0x15;
constexpr uint8_t kGsKeyShift  = 0x16;

ResetKind sysex_reset(const uint8_t* s, uint32_t len) {
    if (len >= 4 && s[0] == kUniversalNonRt && s[2] == kGmMessage && (s[3] == kGmOn || s[3] == kGm2On)) return ResetKind::Gm;
    if (is_gs_dt1(s, len) && s[4] == 0x40 && s[5] == 0x00 && s[6] == 0x7f) return ResetKind::Gs;
    if (is_xg_param(s, len) && s[3] == 0x00 && s[4] == 0x00 && s[5] == 0x7e) return ResetKind::Xg;
    return ResetKind::None;
}

// Параметр партии канала ch по адресу addr; false - не берётся.
bool part_event(bool xg, uint8_t ch, uint32_t addr, uint8_t value, SysexEvent& e) {
    value &= kDataMask;
    if (addr == (xg ? kXgPartMode : kGsForRhythm)) {
        e = {kDrumChannelStatus, ch, static_cast<uint8_t>(value != 0)};
        return true;
    }
    if (addr == (xg ? kXgKeyShift : kGsKeyShift)) {
        e = {kKeyShiftStatus, ch, value};
        return true;
    }
    if (xg && addr == kXgProgram) {
        e = {static_cast<uint8_t>(kStatusProgram | ch), value, 0};
        return true;
    }
    for (const PartParam& p : kParams) {
        if (addr != (xg ? p.xg : p.gs)) continue;
        e = {static_cast<uint8_t>(kStatusControl | ch), p.cc, value};
        return p.cc != cc::kPan || value != 0;
    }
    return false;
}

uint32_t part_events(const uint8_t* s, uint32_t len, SysexEvent* out) {
    if (is_xg_param(s, len) && s[3] == kXgPart && s[4] < kChannels) return part_event(true, s[4], s[5], s[6], out[0]) ? 1u : 0u;
    if (is_xg_part_dump(s, len)) {
        // Размер - без последнего байта: за данными стоит сумма.
        const uint32_t size = static_cast<uint32_t>((s[3] & kDataMask) << 7 | (s[4] & kDataMask));
        uint32_t n          = 0;
        for (uint32_t i = 0; i < size && kXgDumpData + i < len && kXgDumpData + i < kSysexPrefix && n < kMaxSysexEvents; ++i) {
            if (part_event(true, s[6], s[7] + i, s[kXgDumpData + i], out[n])) ++n;
        }
        return n;
    }
    if (!is_gs_dt1(s, len) || s[4] != 0x40 || (s[5] & 0xf0u) != 0x10) return 0;
    const uint8_t ch = gs_block_channel(s[5]);
    if (s[6] == kGsTone && len > 8) {
        out[0] = {static_cast<uint8_t>(kStatusControl | ch), cc::kBankSelect, static_cast<uint8_t>(s[7] & kDataMask)};
        out[1] = {static_cast<uint8_t>(kStatusProgram | ch), static_cast<uint8_t>(s[8] & kDataMask), 0};
        return 2;
    }
    return part_event(false, ch, s[6], s[7], out[0]) ? 1u : 0u;
}

bool sysex_master_volume(const uint8_t* s, uint32_t len, uint8_t& vol) {
    if (is_gs_dt1(s, len) && s[4] == 0x40 && s[5] == 0x00 && s[6] == 0x04) {
        vol = static_cast<uint8_t>(s[7] & 0x7fu);
        return true;
    }
    if (is_xg_param(s, len) && s[3] == 0x00 && s[4] == 0x00 && s[5] == 0x04) {
        vol = static_cast<uint8_t>(s[6] & 0x7fu);
        return true;
    }
    if (len >= 6 && s[0] == kUniversalRt && s[2] == 0x04 && s[3] == 0x01) {
        vol = static_cast<uint8_t>(s[5] & 0x7fu);
        return true;
    }
    return false;
}

constexpr uint8_t kNoField = 0xff;

// Поле блока по адресу XG.
uint8_t variation_field(uint32_t addr) {
    if (addr >= 0x40 && addr < 0x56) return static_cast<uint8_t>(addr - 0x40); // тип и параметры 1..10
    switch (addr) {
        case 0x56:
            return kFxReturn;
        case 0x58:
            return kFxToReverb;
        case 0x5a:
            return kFxConnection;
        case 0x5b:
            return kFxPart;
        default:
            return kNoField;
    }
}
uint8_t insertion_field(uint32_t addr) {
    if (addr < 0x02) return static_cast<uint8_t>(addr);
    if (addr < 0x0c) return static_cast<uint8_t>(kFxShortParam + addr - 0x02);
    if (addr == 0x0c) return kFxPart;
    if (addr >= 0x30 && addr < 0x44) return static_cast<uint8_t>(kFxParam + addr - 0x30);
    return kNoField;
}

uint32_t effect_block_events(const uint8_t* s, uint32_t len, SysexEvent* out) {
    uint32_t n = 0;
    if (is_gs_dt1(s, len) && s[4] == 0x40 && s[5] == 0x01 && s[6] >= 0x50) {
        // Последний байт - сумма.
        for (uint32_t i = 7; i + 1 < len && s[6] - 0x50u + i - 7u < kFxGsParams; ++i) {
            out[n++] = {kEffectBlockStatus, fx_id(kFxGsDelay, static_cast<uint8_t>(s[6] - 0x50u + i - 7u)), s[i]};
        }
        return n;
    }
    if (!is_xg_param(s, len)) return 0;
    const bool variation = s[3] == 0x02 && s[4] == 0x01;
    if (!variation && (s[3] != 0x03 || s[4] >= kFxGsDelay - kFxInsertion)) return 0;
    const uint8_t block = static_cast<uint8_t>(variation ? kFxVariation : kFxInsertion + s[4]);
    for (uint32_t i = 6; i < len && n < kMaxSysexEvents; ++i) {
        const uint32_t addr = s[5] + i - 6u;
        const uint8_t field = variation ? variation_field(addr) : insertion_field(addr);
        if (field != kNoField) out[n++] = {kEffectBlockStatus, fx_id(block, field), s[i]};
    }
    return n;
}

} // namespace

uint32_t sysex_events(const uint8_t* s, uint32_t len, SysexEvent* out) {
    if (const ResetKind kind = sysex_reset(s, len); kind != ResetKind::None) {
        out[0] = {kResetStatus, static_cast<uint8_t>(kind), static_cast<uint8_t>(kind == ResetKind::Gm && s[3] == kGm2On)};
        return 1;
    }
    uint8_t vol = 0;
    if (sysex_master_volume(s, len, vol)) {
        out[0] = {kMasterVolumeStatus, vol, 0};
        return 1;
    }
    uint8_t param = 0, value = 0;
    if (sysex_effect_param(s, len, param, value)) {
        out[0] = {kEffectParamStatus, param, value};
        return 1;
    }
    if (const uint32_t n = effect_block_events(s, len, out)) return n;
    return part_events(s, len, out);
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
