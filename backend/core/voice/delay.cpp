// SPDX-License-Identifier: MIT
#include "core/voice/delay.h"

#include "platform/hot_path.h"
#include "util/saturate.h"

#include "core/audio/sound_source.h"

namespace soundsinth::engine {
namespace {

constexpr uint32_t kLineMask = model::kDelayLineLen - 1u;
static_assert((model::kDelayLineLen & kLineMask) == 0, "the delay line is a power of two");

// Вход в линию - вдвое тише, на выходе обратно: сумма посылов многих
// голосов выходит за int16.
constexpr uint32_t kInputShift = 1;
constexpr uint32_t kLevelBits  = 14;
constexpr uint32_t kDampBits   = 12;

bool silent_input(const int32_t* bus, uint32_t n_frames) {
    int32_t any = 0;
    for (uint32_t i = 0; i < n_frames; ++i) {
        any |= bus[i];
    }
    return any == 0;
}

} // namespace

// Раз на блок рендера, в SRAM - как хорус.
void SOUNDSINTH_HOT_PATH(delay_process)(Delay& d, const int32_t* bus, int32_t* mix_l, int32_t* mix_r, int32_t* rev_bus, uint32_t n_frames) {
    constexpr int32_t kOne = 1 << audio::kMixFracBits;
    if (d.silent >= model::kDelayLineLen && silent_input(bus, n_frames)) return;
    const model::DelayConfig c = d.cfg;
    int16_t* const line        = d.line;
    const int32_t rev          = rev_bus != nullptr ? c.reverb_q14 : 0;
    uint32_t pos               = d.pos;
    int32_t damp               = d.damp_q2;
    int32_t written            = 0;
    for (uint32_t i = 0; i < n_frames; ++i, ++pos) {
        // Деление к нулю, а не сдвиг: иначе хвост застревает на -1.
        damp               += ((line[(pos - c.loop) & kLineMask] * 4 - damp) * c.damp_q12) / (1 << kDampBits);
        const int32_t back  = (damp / 4 * c.feedback_q15) / 32768;
        const int16_t in    = static_cast<int16_t>(util::sat_s16((bus[i] >> kInputShift) + back));
        const int32_t mid   = line[(pos - c.center) & kLineMask] * c.center_q14;
        // Отвод не больше 32768, уровень - 32512: сумма двух в int32.
        const int32_t l        = (line[(pos - c.left) & kLineMask] * c.left_q14 + mid) / (1 << (kLevelBits - kInputShift));
        const int32_t r        = (line[(pos - c.right) & kLineMask] * c.right_q14 + mid) / (1 << (kLevelBits - kInputShift));
        line[pos & kLineMask]  = in;
        written               |= in;
        mix_l[i]              += l * kOne;
        mix_r[i]              += r * kOne;
        if (rev != 0) rev_bus[i] += ((l + r) / 8 * rev) / (1 << (kLevelBits - 2));
    }
    d.pos     = pos & kLineMask;
    d.damp_q2 = damp;
    d.silent  = written != 0 ? 0 : d.silent + n_frames;
}

} // namespace soundsinth::engine
