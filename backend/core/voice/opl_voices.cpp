// SPDX-License-Identifier: MIT
#include "core/voice/opl_voices.h"

#include <cstring>

#include "core/voice/voice_link.h"

namespace soundsinth::engine {

namespace {

constexpr uint32_t kClockHz    = 14318180;
constexpr uint32_t kChipRateHz = 49716;   // kClockHz / 288
constexpr uint32_t kTopMilliHz = 6208431; // выше чип не играет

// Вес чипа при Song::opl_volume 48: отсчёт OPL3 против сэмпла - как у OpenMPT.
constexpr int32_t kGainAt48 = 193;

} // namespace

SOUNDSINTH_COLD OplSound::OplSound(uint8_t volume) : rate(chips::box_rate(kClockHz, chips::Opl3Chip::divider(true))), gain(kGainAt48 * volume / 48) {}

SOUNDSINTH_NOINLINE void OplSound::write(uint8_t bank, const uint8_t* pairs, uint8_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        chip.fm.write((static_cast<uint32_t>(bank) << 8) | pairs[2 * i], pairs[2 * i + 1]);
    }
}

SOUNDSINTH_COLD OplVoices::OplVoices(VoiceLink* link) : link_(link) {
    std::memset(voice_of_, kNone, sizeof(voice_of_));
    std::memset(channel_of_, kNone, sizeof(channel_of_));
    port(1, 0x05, 1); // режим OPL3: 18 каналов и стороны
    port(1, 0x04, 0); // без каналов по четыре оператора
    flush();
}

uint8_t OplVoices::allocate(uint8_t ch) {
    if (holds(ch)) return voice_of_[ch];
    uint8_t pick = kNone;
    for (uint8_t v = 0; v < kVoices; ++v) {
        if (channel_of_[v] == kNone) {
            pick = v;
            break;
        }
        if (!keyed(v)) pick = v;
    }
    if (pick == kNone) return kNone; // все 18 звучат
    if (channel_of_[pick] != kNone) voice_of_[channel_of_[pick]] = kNone;
    channel_of_[pick] = ch;
    voice_of_[ch]     = pick;
    return pick;
}

void OplVoices::patch(uint8_t ch, const model::OplPatch& p) {
    const uint8_t v = allocate(ch);
    if (v == kNone) return;
    patch_[v] = p;
    for (uint8_t r = 0; r <= kConnection; ++r) {
        set(v, r, p.reg[r]);
    }
}

void OplVoices::key_off(uint8_t ch) {
    if (!holds(ch)) return;
    const uint8_t v = voice_of_[ch];
    set(v, kKeyBlock, regs_[v][kKeyBlock] & ~0x20u);
}

void OplVoices::cut(uint8_t ch) {
    if (!holds(ch)) return;
    key_off(ch);
    const uint8_t v = voice_of_[ch];
    set(v, kLevelCar, patch_[v].reg[kLevelCar] | 0x3fu);
    if ((patch_[v].reg[kConnection] & 1u) != 0) set(v, kLevelMod, patch_[v].reg[kLevelMod] | 0x3fu);
}

void OplVoices::cut_all() {
    for (uint32_t ch = 0; ch < SOUNDSINTH_MAX_CHANNELS; ++ch) {
        cut(static_cast<uint8_t>(ch));
    }
    flush();
}

void OplVoices::tone(uint8_t ch, uint32_t milli_hz) {
    if (!holds(ch)) return;
    const uint8_t v = voice_of_[ch];
    uint32_t block  = 7;
    uint32_t fnum   = 1023;
    if (milli_hz <= kTopMilliHz) {
        // Самый низкий блок, где номер частоты влезает в 10 разрядов.
        block = 0;
        while (block < 7 && milli_hz > (kTopMilliHz >> (7 - block))) {
            ++block;
        }
        constexpr uint64_t kDiv = uint64_t{kChipRateHz} * 1000u;
        fnum                    = static_cast<uint32_t>(((static_cast<uint64_t>(milli_hz) << (20 - block)) + kDiv / 2u) / kDiv);
    }
    set(v, kFnumLow, static_cast<uint8_t>(fnum));
    set(v, kKeyBlock, static_cast<uint8_t>(0x20u | (block << 2) | (fnum >> 8)));
}

void OplVoices::level(uint8_t ch, uint8_t volume, uint8_t pan, bool sides) {
    if (!holds(ch)) return;
    const uint8_t v          = voice_of_[ch];
    const model::OplPatch& p = patch_[v];
    // Громкость ослабляет уровень тембра; у параллельных операторов - обоих.
    const auto scaled = [volume](uint8_t ksl_level) -> uint8_t {
        if (volume >= 63u) return ksl_level;
        const uint32_t w = volume != 0 ? volume + 1u : 0u;
        return static_cast<uint8_t>((ksl_level & 0xc0u) | (63u - (63u - (ksl_level & 0x3fu)) * w / 64u));
    };
    if ((p.reg[kConnection] & 1u) != 0) set(v, kLevelMod, scaled(p.reg[kLevelMod]));
    set(v, kLevelCar, scaled(p.reg[kLevelCar]));
    // Границы трёх положений панорамы - как у OpenMPT, 85 и 170 из 256.
    const uint32_t left  = sides && pan * 4u <= 170u ? 0x10u : 0u;
    const uint32_t right = sides && pan * 4u >= 85u ? 0x20u : 0u;
    set(v, kConnection, static_cast<uint8_t>((p.reg[kConnection] & 0x0fu) | left | right));
}

void OplVoices::set(uint8_t v, uint8_t reg, uint8_t value) {
    if (regs_[v][reg] == value) return;
    regs_[v][reg] = value;
    // Первый оператор канала 0..8; второй - через три.
    static constexpr uint8_t kOperator[9] = {0, 1, 2, 8, 9, 10, 16, 17, 18};
    static constexpr uint8_t kBase[kRegs] = {0x20, 0x20, 0x40, 0x40, 0x60, 0x60, 0x80, 0x80, 0xe0, 0xe0, 0xc0, 0xa0, 0xb0};
    const uint8_t c                       = v % 9u;
    const uint32_t at                     = reg < kConnection ? kOperator[c] + (reg & 1u) * 3u : c;
    port(v / 9u, static_cast<uint8_t>(kBase[reg] + at), value);
}

void OplVoices::port(uint8_t bank, uint8_t reg, uint8_t value) {
    if (count_ == kPairs || (count_ != 0 && bank != bank_)) flush();
    bank_                  = bank;
    pairs_[2 * count_]     = reg;
    pairs_[2 * count_ + 1] = value;
    ++count_;
}

void OplVoices::flush() {
    if (count_ == 0) return;
    link_->opl_write(bank_, pairs_, count_);
    count_ = 0;
}

} // namespace soundsinth::engine
