// SPDX-License-Identifier: MIT
#include "core/chiptune/ym_fx.h"

#include <cstring>
#include <new>

#include "platform/compiler.h"
#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kMfpHz      = 2457600; // таймеры MFP Atari ST
constexpr uint32_t kPhases     = 32;      // место записи внутри отсчёта (kCmdAyPhase)
constexpr uint8_t kPrescale[8] = {0, 4, 10, 16, 50, 64, 100, 200};
constexpr uint32_t kRowBytes   = 16;
// Отсчёт ударной 0-255 в громкость YM2149: ближайший уровень, пороги -
// середины между уровнями ЦАП.
constexpr uint8_t kDrumStep[15] = {1, 3, 5, 7, 9, 13, 18, 24, 34, 46, 63, 87, 120, 165, 224};
// Sinus SID: (sin(j * 45 градусов) + 1) / 2, в 1/256.
constexpr uint16_t kSinus[8] = {128, 219, 256, 219, 128, 37, 0, 37};

} // namespace

SOUNDSINTH_COLD uint32_t YmFx::need(const uint8_t* d, uint32_t size) {
    const uint32_t packed = Dump::need(d, size);
    return packed != 0 ? packed : size;
}

SOUNDSINTH_COLD bool YmFx::open(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t cap, Lh5Work& work) {
    new (this) YmFx();
    if (Dump::need(d, size) != 0) return dump_.open(d, size, mem, cap, &work) && dump_.fx();
    if (cap < size) return false;
    std::memcpy(mem, d, size);
    return dump_.open(mem, size, nullptr, 0, nullptr) && dump_.fx();
}

uint8_t YmFx::drum_level(uint8_t v) const {
    if (dump_.drums().four_bits) return v & 15u;
    if (dump_.drums().is_signed) v ^= 0x80u;
    uint8_t level = 0;
    while (level < 15 && v >= kDrumStep[level]) {
        ++level;
    }
    return level;
}

// Слот на новый кадр: code - вид и канал (YM6), scale и count - делитель и
// счётчик таймера. Кадр без эффекта гасит его, кроме ударной: она играет,
// пока тон и шум канала выключены.
void YmFx::arm(Slot& s, uint8_t code, uint8_t scale, uint8_t count, ChipRegs& out) {
    const uint8_t channel = (code >> 4) & 3u;
    if (channel != 0 && scale != 0 && count != 0) {
        uint8_t& volume = out.r[kAyRegVolumeA + channel - 1u];
        const Fx type   = static_cast<Fx>(code >> 6);
        const bool on   = s.channel == channel && s.type == type;
        s.type          = type;
        s.channel       = channel;
        s.param         = type == Fx::Drum ? volume & 31u : volume & 15u;
        s.period        = vgm::fmt::kLogRate * kPrescale[scale] * count;
        if (s.period < kMfpHz) s.period = kMfpHz; // не чаще отсчёта выхода
        if (!on) s.level = 0;
        if (!on || s.left > s.period) s.left = 0;
        if (type == Fx::Drum) {
            s.pos   = 0;
            s.left  = 0;
            s.level = 0;
            if (s.param >= dump_.drums().count) s.channel = 0; // отсчётов нет - канал молчит
        } else if (type == Fx::Sid) {
            if (s.level != 0) s.level = s.param;
        }
        if (type != Fx::Buzzer) volume = s.level;
        return;
    }
    if (s.channel == 0) return;
    const uint8_t mask = static_cast<uint8_t>((kAyMixerToneOffA | kAyMixerNoiseOffA) << (s.channel - 1u));
    if (s.type == Fx::Drum && (out.r[kAyRegMixer] & mask) == mask) {
        out.r[kAyRegVolumeA + s.channel - 1u] = s.level;
    } else {
        s.channel = 0;
    }
}

void YmFx::tick(Slot& s, uint32_t sample, uint32_t phase, const CmdSink& sink) {
    uint8_t reg = static_cast<uint8_t>(kAyRegVolumeA + s.channel - 1u);
    uint8_t val = 0;
    switch (s.type) {
        case Fx::Sid:
            val = s.level = s.level != 0 ? uint8_t{0} : s.param;
            break;
        case Fx::Sinus:
            val = s.level = static_cast<uint8_t>((s.param * kSinus[s.pos] + 128u) >> 8);
            s.pos         = (s.pos + 1u) & 7u;
            break;
        case Fx::Drum: {
            uint32_t size       = 0;
            const uint8_t* data = dump_.drum(s.param, size);
            if (s.pos >= size) {
                s.channel = 0; // кончилась: уровень последнего отсчёта держится до кадра
                return;
            }
            val = s.level = drum_level(data[s.pos++]);
            break;
        }
        case Fx::Buzzer:
            reg = kAyRegEnvShape;
            val = s.param;
            break;
    }
    if (reg != kAyRegEnvShape) prev_[reg] = val;
    const uint8_t b[4] = {vgm::fmt::kCmdAyPhase, reg, val, static_cast<uint8_t>(phase)};
    sink.write(sink.self, sample, b, sizeof(b));
}

void YmFx::frame(const CmdSink& sink) {
    uint8_t row[kRowBytes];
    for (uint32_t r = 0; r < kRowBytes; ++r) {
        row[r] = dump_.next(r);
    }
    ChipRegs out;
    dump_.frame(out);
    // YM5: слот 1 - только SID, слот 2 - только ударная; у YM6 вид - в коде.
    const bool ym6 = dump_.version() == 0x600u;
    arm(slot_[0], ym6 ? row[1] : row[1] & 0x30u, row[6] >> 5, row[14], out);
    arm(slot_[1], ym6 ? row[3] : static_cast<uint8_t>((row[3] & 0x30u) | 0x40u), row[8] >> 5, row[15], out);

    for (uint32_t r = 0; r < kAySoundRegs; ++r) {
        const uint8_t v = out.r[r];
        if (r == kAyRegEnvShape ? !out.env : !first_ && v == prev_[r]) continue;
        prev_[r]           = v;
        const uint8_t b[3] = {vgm::fmt::kCmdAy, static_cast<uint8_t>(r), v};
        sink.write(sink.self, 0, b, sizeof(b));
    }
    first_ = false;

    rest_   += vgm::fmt::kLogRate;
    period_  = rest_ / dump_.rate();
    rest_   %= dump_.rate();
    // Тики обоих таймеров по времени; at - место в кадре.
    const uint64_t end = static_cast<uint64_t>(period_) * kMfpHz;
    for (uint64_t at = 0;;) {
        Slot* first = nullptr;
        for (Slot& s : slot_) {
            if (s.channel != 0 && (first == nullptr || s.left < first->left)) first = &s;
        }
        const uint64_t step = first != nullptr && at + first->left < end ? first->left : end - at;
        for (Slot& s : slot_) {
            if (s.channel != 0) s.left -= static_cast<uint32_t>(step < s.left ? step : s.left);
        }
        at += step;
        if (at >= end) break;
        first->left       = first->period;
        const auto sample = static_cast<uint32_t>(at / kMfpHz);
        tick(*first, sample, static_cast<uint32_t>(at % kMfpHz) / (kMfpHz / kPhases), sink);
    }
}

} // namespace soundsinth::chiptune
