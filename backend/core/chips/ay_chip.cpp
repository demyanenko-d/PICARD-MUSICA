// SPDX-License-Identifier: MIT
#include "core/chips/ay_chip.h"

#include "platform/hot_path.h"

#include "core/chips/lfsr_jump.h"

namespace soundsinth::chips {

static_assert([] {
    constexpr uint8_t kMask[AyChip::kRegs] = {0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0x1f, 0xff, 0x1f, 0x1f, 0x1f, 0xff, 0xff, 0x0f, 0xff, 0xff};
    for (uint32_t r = 0; r < AyChip::kRegs; ++r) {
        if (AyChip::reg_mask(r) != kMask[r]) return false;
    }
    return true;
}());

namespace {

// Огибающая: два участка на форму. В SRAM, как и код чипа: читается при
// каждом шаге огибающей.
enum Seg : uint8_t { kDown, kUp, kHoldTop, kHoldBottom };
SOUNDSINTH_HOT_PATH_ATTR("ay_env_seg")
constexpr Seg kEnvSeg[16][2] = {
    {kDown, kHoldBottom}, {kDown, kHoldBottom}, {kDown, kHoldBottom}, {kDown, kHoldBottom}, {kUp, kHoldBottom}, {kUp, kHoldBottom},
    {kUp, kHoldBottom},   {kUp, kHoldBottom},   {kDown, kDown},       {kDown, kHoldBottom}, {kDown, kUp},       {kDown, kHoldTop},
    {kUp, kUp},           {kUp, kHoldTop},      {kUp, kDown},         {kUp, kHoldBottom},
};

bool is_hold(Seg s) {
    return s == kHoldTop || s == kHoldBottom;
}

// Шум - линейный регистр сдвига на 17 разрядов.
constexpr uint32_t lfsr_step(uint32_t s) {
    return (s >> 1) | (((s ^ (s >> 3)) & 1u) << 16);
}
constexpr LfsrJump<17, lfsr_step> kLfsrJump{};

} // namespace

uint64_t AyChip::retime(uint64_t last, uint32_t period, uint64_t now, uint64_t next) {
    if (next == kNever) return kNever;
    // Счётчик не сбрасывается: дошёл до нового периода - сработает на
    // следующем такте.
    const uint64_t at = last + period;
    return at > now ? at : now + 1u;
}

void AyChip::set_tone_period(uint32_t c) {
    uint32_t p = regs_[2u * c] | (static_cast<uint32_t>(regs_[2u * c + 1u]) << 8);
    if (p == 0) p = 1;
    p               <<= shift_;
    tone_period_[c]   = p;
    tone_mean_[c]     = out_.shorter_than_sample(p);
    tone_next_[c]     = retime(tone_last_[c], p, now_, tone_next_[c]);
}

void AyChip::set_noise_period() {
    const uint32_t np = regs_[kRegNoise] ? regs_[kRegNoise] : 1u;
    noise_period_     = (2u * np) << shift_;
    noise_next_       = retime(noise_last_, noise_period_, now_, noise_next_);
}

void AyChip::set_env_period() {
    const uint32_t ep = regs_[kRegEnvLo] | (static_cast<uint32_t>(regs_[kRegEnvHi]) << 8);
    env_period_       = (ep ? ep : 1u) << shift_;
    env_next_         = retime(env_last_, env_period_, now_, env_next_);
}

void AyChip::reset_segment() {
    const Seg s = kEnvSeg[env_shape_][env_segment_];
    env_value_  = (s == kDown || s == kHoldTop) ? 31 : 0;
}

void AyChip::set_envelope_shape() {
    env_shape_   = regs_[kRegEnvShape] & 0x0fu;
    env_segment_ = 0;
    reset_segment();
    env_last_ = now_;
    env_next_ = is_hold(kEnvSeg[env_shape_][0]) ? kNever : now_ + env_period_;
}

// Шаги огибающей разом. Непрерывная форма повторяется через 64 шага, у
// формы с удержанием оно наступает не позже 64-го.
void AyChip::env_advance(uint64_t k) {
    const bool holds = is_hold(kEnvSeg[env_shape_][0]) || is_hold(kEnvSeg[env_shape_][1]);
    k                = holds ? (k > 64u ? 64u : k) : k % 64u;
    for (; k != 0 && !is_hold(kEnvSeg[env_shape_][env_segment_]); --k) {
        env_step();
    }
}

// Таймеры, которых не слышно, событий не ставят: здесь их счёт доходит до
// текущего такта разом - число срабатываний делением, их итог - чётностью
// у тона, прыжком у шума, шагами у огибающей.
void AyChip::catch_up() {
    for (uint32_t c = 0; c < kChannels; ++c) {
        if (tone_on_[c] || tone_next_[c] > now_) continue;
        const uint64_t k  = (now_ - tone_next_[c]) / tone_period_[c] + 1u;
        tone_[c]         ^= static_cast<uint8_t>(k & 1u);
        tone_last_[c]     = tone_next_[c] + (k - 1u) * tone_period_[c];
        tone_next_[c]     = tone_last_[c] + tone_period_[c];
    }
    if (!noise_on_ && noise_next_ <= now_) {
        const uint64_t k = (now_ - noise_next_) / noise_period_ + 1u;
        lfsr_            = kLfsrJump(lfsr_, k);
        noise_last_      = noise_next_ + (k - 1u) * noise_period_;
        noise_next_      = noise_last_ + noise_period_;
    }
    if (!env_on_ && env_next_ <= now_) {
        const uint64_t k = (now_ - env_next_) / env_period_ + 1u;
        env_advance(k);
        env_last_ = env_next_ + (k - 1u) * env_period_;
        env_next_ = is_hold(kEnvSeg[env_shape_][env_segment_]) ? kNever : env_last_ + env_period_;
    }
}

void AyChip::settle() {
    catch_up();
}

// Слышен ли таймер: тон - канал его пропускает, не средний и громкость не
// ноль; шум - так хоть у одного канала; огибающая - включена хоть у одного.
// Уровни ЦАП 0 и 1 - ноль: громкость 0 молчит.
void AyChip::update_activity() {
    const uint8_t mix = regs_[kRegMixer];
    noise_on_         = false;
    env_on_           = false;
    for (uint32_t c = 0; c < kChannels; ++c) {
        const uint8_t v  = regs_[kRegVolume + c];
        const bool loud  = (v & kVolEnv) != 0 || (v & kVolMask) != 0;
        tone_on_[c]      = loud && !tone_mean_[c] && (mix & (1u << c)) == 0;
        noise_on_       |= loud && (mix & (8u << c)) == 0;
        env_on_         |= (v & kVolEnv) != 0;
    }
}

void AyChip::env_step() {
    const Seg s = kEnvSeg[env_shape_][env_segment_];
    if (s == kUp) {
        if (++env_value_ > 31) {
            env_segment_ ^= 1u;
            reset_segment();
        }
    } else if (s == kDown) {
        if (--env_value_ < 0) {
            env_segment_ ^= 1u;
            reset_segment();
        }
    }
}

int32_t AyChip::level(uint32_t c) const {
    return (dac_[amp(c)] * gate(c)) >> 1;
}

// Позиция такта - два деления; событие без смены уровня (шаг шума с тем же
// разрядом, перепад тона закрытого канала) её не считает.
void AyChip::emit(uint64_t t) {
    int32_t y[kChannels];
    if (single_output()) {
        // st_level() сводит все три канала в первый.
        y[0] = st_level();
        y[1] = 0;
        y[2] = 0;
    } else {
        for (uint32_t c = 0; c < kChannels; ++c) {
            y[c] = level(c);
        }
    }
    bool changed = false;
    for (uint32_t c = 0; c < kChannels; ++c) {
        changed |= y[c] != out_.level(c);
    }
    if (!changed) return;
    const auto p = out_.at(t);
    for (uint32_t c = 0; c < kChannels; ++c) {
        out_.put(p, c, y[c]);
    }
}

void AyChip::step_to(uint64_t t) {
    for (;;) {
        uint64_t e = kNever;
        if (noise_on_) e = noise_next_;
        if (env_on_ && env_next_ < e) e = env_next_;
        for (uint32_t c = 0; c < kChannels; ++c) {
            if (tone_on_[c] && tone_next_[c] < e) e = tone_next_[c];
        }
        if (e > t) break;
        for (uint32_t c = 0; c < kChannels; ++c) {
            if (!tone_on_[c] || tone_next_[c] != e) continue;
            tone_[c]      ^= 1u;
            tone_last_[c]  = e;
            tone_next_[c]  = e + tone_period_[c];
        }
        if (noise_on_ && noise_next_ == e) {
            lfsr_       = lfsr_step(lfsr_);
            noise_last_ = e;
            noise_next_ = e + noise_period_;
        }
        if (env_on_ && env_next_ == e) {
            env_step();
            env_last_ = e;
            env_next_ = is_hold(kEnvSeg[env_shape_][env_segment_]) ? kNever : e + env_period_;
        }
        emit(e);
    }
    if (t > now_) now_ = t;
}

void AyChip::begin(uint32_t n, Row* rows) {
    const uint64_t first = out_.begin(n, rows);
    if (now_ < first) now_ = first;
}

void AyChip::run_to(uint64_t units) {
    step_to(units < out_.last() ? units : out_.last());
}

void AyChip::write(uint8_t reg, uint8_t value) {
    catch_up();
    reg        &= 0x0fu;
    regs_[reg]  = value & reg_mask(reg);
    switch (reg) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
            set_tone_period(reg >> 1);
            break;
        case 6:
            set_noise_period();
            break;
        case 11:
        case 12:
            set_env_period();
            break;
        case 13:
            set_envelope_shape();
            break;
        default:
            break;
    }
    update_activity();
    emit(now_);
}

bool AyChip::end(int16_t* const out[kChannels]) {
    step_to(out_.last());
    return out_.end(out);
}

} // namespace soundsinth::chips
