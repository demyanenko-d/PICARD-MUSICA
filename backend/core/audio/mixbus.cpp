// SPDX-License-Identifier: MIT
#include "core/audio/mixbus.h"

#include <cstring>

#include "platform/compiler.h"
#include "util/saturate.h"

#include "core/sample_rate.h"

namespace soundsinth::audio {

namespace {

// Из Q24.8 в целые единицы int16 с округлением к ближайшему - один раз на
// всю сумму. Сдвиг знакового вправо арифметический (GCC, MSVC): -1.5 -> -1,
// 1.5 -> 2, смещения нуля нет.
constexpr int32_t round_q24_8(int32_t x) {
    return (x + (1 << (kMixFracBits - 1))) >> kMixFracBits;
}

} // namespace

// Мягкое насыщение: до порога сигнал не трогается, выше
// y = порог + запас * u/(1+u), u = (|x| - порог) / запас, запас = шкала -
// порог; шкалу выход не переходит. Точно, одно деление UDIV на отсчёт выше
// порога.
void MixBus::set_soft_knee(int32_t knee) {
    if (knee < 1) knee = 1;
    if (knee > 32000) knee = 32000;
    soft_knee_            = knee;
    const uint32_t span_u = static_cast<uint32_t>(util::kInt16Max - knee);
    soft_span_sq_         = span_u * span_u; // до 32766^2, в uint32 влезает
}

inline int32_t MixBus::soft_clip(int32_t x) const {
    const int32_t a = x < 0 ? -x : x; // |x| до 8.4 млн (запас шины), переполнения нет
    if (a <= soft_knee_) return x;
    const uint32_t over = static_cast<uint32_t>(a - soft_knee_);
    // Частное усекается вниз, выход - вверх меньше чем на единицу; не выше
    // 32767: при частном 0 ровно порог + запас. С ростом входа частное не
    // растёт - монотонно.
    const uint32_t span = static_cast<uint32_t>(util::kInt16Max - soft_knee_);
    const int32_t y     = util::kInt16Max - static_cast<int32_t>(soft_span_sq_ / (span + over));
    return x < 0 ? -y : y;
}

bool MixBus::add_source(SoundSource* source) {
    if (source_count_ >= kMaxSources) {
        return false;
    }
    sources_[source_count_++] = source;
    return true;
}

bool MixBus::add_machine_source(SoundSource* source) {
    if (machine_count_ >= kMaxMachineSources) return false;
    machine_[machine_count_++] = source;
    return true;
}

bool MixBus::add_live_source(SoundSource* source) {
    if (live_count_ >= kMaxLiveSources) return false;
    live_[live_count_++] = source;
    return true;
}

void MixBus::remove_source(SoundSource* source) {
    for (uint32_t i = 0; i < source_count_; ++i) {
        if (sources_[i] == source) {
            sources_[i] = sources_[--source_count_];
            return;
        }
    }
}

// Лимитер прямого хода: без буфера, задержки и обратной связи. Пик кадра
// известен до записи кадра, ужатие ложится на тот же кадр, перелёта нет,
// потолок соблюдается точно без просмотра вперёд.
//
// Отдельным проходом, а не веткой основного цикла: без лимитера цена - одно
// сравнение на буфер, и трекерные форматы совпадают с эталонными плеерами.
// Деление - только на кадре выше порога компрессора или потолка, умножения
// пропускаются, пока усиление ровно единица.
void MixBus::apply_limiter(uint32_t n_frames) {
    for (uint32_t i = 0; i < n_frames; ++i) {
        const int32_t l = mix_l_[i];
        const int32_t r = mix_r_[i];
        // Модуль относительно своей границы: шкала несимметрична, -32768
        // законен, +32768 нет. ~x = -x-1 даёт ровно это одной командой.
        // Иначе законный -32768 считался бы перегрузом, и лимитер трогал
        // бы неклипующие файлы (на GeneralUser - шесть рендеров из 32).
        const int32_t al   = l < 0 ? ~l : l;
        const int32_t ar   = r < 0 ? ~r : r;
        const int32_t peak = al > ar ? al : ar;

        // Компрессор: поджимает всё громче порога на долю AMOUNT. Полку
        // не гарантирует, за это отвечает лимитер ниже.
        if (peak > comp_threshold_) {
            const int32_t q      = static_cast<int32_t>((static_cast<uint32_t>(comp_threshold_) << kQ15Shift) / static_cast<uint32_t>(peak));
            const int32_t target = kUnityGain - (((kUnityGain - q) * comp_amount_) >> kQ15Shift);
            if (target < gain_) gain_ = target;
        }
        // Лимитер. Порог - сама шкала: на неклипующем материале лимитер не
        // срабатывает; при выключенном компрессоре выход не меняется.
        // Внешнее сравнение с порогом убирает умножение из обычного кадра.
        if (peak > SOUNDSINTH_MIDI_LIMITER_CEILING) {
            const int32_t after = static_cast<int32_t>((static_cast<int64_t>(peak) * gain_) >> kQ15Shift);
            if (after > SOUNDSINTH_MIDI_LIMITER_CEILING) {
                // Деление 32-битное беззнаковое: потолок<<15 = 1073709056
                // влезает в uint32. С int64 компилятор вызывает
                // __aeabi_ldivmod вместо одной UDIV.
                gain_ = static_cast<int32_t>((static_cast<uint32_t>(SOUNDSINTH_MIDI_LIMITER_CEILING) << kQ15Shift) / static_cast<uint32_t>(peak));
            }
        }

        if (gain_ < kUnityGain) {
            mix_l_[i] = static_cast<int32_t>((static_cast<int64_t>(mix_l_[i]) * gain_) >> kQ15Shift);
            mix_r_[i] = static_cast<int32_t>((static_cast<int64_t>(mix_r_[i]) * gain_) >> kQ15Shift);
            ++limited_frames_;
            if (static_cast<uint32_t>(gain_) < min_gain_) min_gain_ = static_cast<uint32_t>(gain_);

            // Восстановление: за кадр добирается 1/2^N недостающего.
            // Единица снизу обязательна: при недостаче меньше 2^N сдвиг
            // даёт ноль, усиление навсегда остаётся ниже единицы, каждый
            // кадр умножается и попадает в limited_frames.
            const int32_t lack  = kUnityGain - gain_;
            const int32_t step  = lack >> SOUNDSINTH_MIDI_LIMITER_RELEASE_SHIFT;
            gain_              += step > 0 ? step : 1;
        }
    }
}

// Разрыв: скачок хотя бы одного канала больше kJumpThreshold. Редкая ветка.
SOUNDSINTH_NOINLINE void MixBus::count_jump(int32_t dl, int32_t dr) {
    const int32_t al = dl < 0 ? -dl : dl;
    const int32_t ar = dr < 0 ? -dr : dr;
    const int32_t d  = al > ar ? al : ar;
    ++jumps_;
    if (static_cast<uint32_t>(d) > max_jump_) max_jump_ = static_cast<uint32_t>(d);
}

// Кадр выше порога мягкого насыщения хотя бы в одном канале. Редкая ветка.
SOUNDSINTH_NOINLINE void MixBus::soft_clip_frame(int32_t l, int32_t r, int32_t& out_l, int32_t& out_r) {
    out_l = soft_clip(l);
    out_r = soft_clip(r);
    if (out_l != l || out_r != r) ++soft_clipped_;
}

// Один проход по кадру: округление (если лимитера нет), насыщение, счёт
// полки и разрывов, запись кадра. Прошлый кадр и серия полки - в локальных,
// в члены - после цикла.
template <MixBus::Round kRound, MixBus::Clip kClip>
void MixBus::write_frames(int16_t* dst_interleaved, uint32_t n_frames) {
    const uint32_t knee = static_cast<uint32_t>(soft_knee_);
    int32_t prev_l      = prev_l_;
    int32_t prev_r      = prev_r_;
    uint32_t run        = run_;
    for (uint32_t i = 0; i < n_frames; ++i) {
        int32_t l = mix_l_[i];
        int32_t r = mix_r_[i];
        if constexpr (kRound == Round::kHere) {
            l = round_q24_8(l);
            r = round_q24_8(r);
        }
        int32_t out_l;
        int32_t out_r;
        bool over;
        if constexpr (kClip == Clip::kSoft) {
            // Мягкое насыщение - вместо полки (set_soft_clip). Полка считается
            // до него: сколько раз сумма уходила за шкалу.
            over  = static_cast<uint32_t>(l + 32768) > 65535u || static_cast<uint32_t>(r + 32768) > 65535u;
            out_l = l;
            out_r = r;
            if (static_cast<uint32_t>(l) + knee > 2u * knee || static_cast<uint32_t>(r) + knee > 2u * knee) {
                soft_clip_frame(l, r, out_l, out_r);
            }
        } else {
            out_l = util::sat_s16(l);
            out_r = util::sat_s16(r);
            over  = ((out_l ^ l) | (out_r ^ r)) != 0;
        }
        // Полка считается по кадру: важно, сколько подряд звук стоит на шкале
        // (одиночный отсчёт не слышен, полка в миллисекунды слышна).
        if (over) {
            ++clipped_;
            if (++run > longest_run_) longest_run_ = run;
        } else {
            run = 0;
        }
        const int32_t dl         = out_l - prev_l;
        const int32_t dr         = out_r - prev_r;
        constexpr uint32_t kJump = static_cast<uint32_t>(kJumpThreshold);
        if (static_cast<uint32_t>(dl) + kJump > 2u * kJump || static_cast<uint32_t>(dr) + kJump > 2u * kJump) {
            count_jump(dl, dr);
        }
        prev_l = out_l;
        prev_r = out_r;
        // Кадр одной записью слова.
        const uint32_t frame = static_cast<uint16_t>(out_l) | (static_cast<uint32_t>(static_cast<uint16_t>(out_r)) << 16);
        std::memcpy(dst_interleaved + i * 2, &frame, sizeof(frame));
    }
    prev_l_ = prev_l;
    prev_r_ = prev_r;
    run_    = run;
}

void MixBus::set_highpass_hz(uint32_t hz, uint32_t sample_rate_hz) {
    if (hz == 0 || sample_rate_hz == 0) {
        hp_a_q30_ = 0;
        return;
    }
    constexpr double kTwoPi = 6.283185307179586;
    const double a          = 1.0 / (1.0 + kTwoPi * static_cast<double>(hz) / static_cast<double>(sample_rate_hz));
    hp_a_q30_               = static_cast<int32_t>(a * static_cast<double>(1 << 30) + 0.5);
}

// Q24.8 на входе и выходе, коэффициент Q30, произведение в 64 битах.
// Остаток округления идёт в следующий шаг: без него спад замирает, когда шаг
// меньше младшего разряда, и на тишине стоит сдвиг до 2.7 единицы int16 при 5 Гц.
void MixBus::apply_highpass(Highpass& hp, int32_t* l_io, int32_t* r_io, uint32_t n_frames) {
    const int64_t a = hp_a_q30_;
    int32_t xl      = hp.x_l;
    int32_t xr      = hp.x_r;
    int32_t yl      = hp.y_l;
    int32_t yr      = hp.y_r;
    int64_t el      = hp.e_l;
    int64_t er      = hp.e_r;
    for (uint32_t i = 0; i < n_frames; ++i) {
        const int32_t l     = l_io[i];
        const int32_t r     = r_io[i];
        const int64_t acc_l = a * (static_cast<int64_t>(yl) + l - xl) + el;
        const int64_t acc_r = a * (static_cast<int64_t>(yr) + r - xr) + er;
        yl                  = static_cast<int32_t>(acc_l >> 30);
        yr                  = static_cast<int32_t>(acc_r >> 30);
        el                  = acc_l - (static_cast<int64_t>(yl) << 30);
        er                  = acc_r - (static_cast<int64_t>(yr) << 30);
        xl                  = l;
        xr                  = r;
        l_io[i]             = yl;
        r_io[i]             = yr;
    }
    hp.x_l = xl;
    hp.x_r = xr;
    hp.y_l = yl;
    hp.y_r = yr;
    hp.e_l = static_cast<int32_t>(el);
    hp.e_r = static_cast<int32_t>(er);
}

// Усиление блока целиком: авторегулировка и длинное затухание перед концом
// трека.
void MixBus::apply_level(uint32_t n_frames) {
    // 2^(i/16) в Q12.
    static constexpr uint16_t kExp[17] = {4096, 4277, 4467, 4664, 4871, 5087, 5312, 5547, 5793, 6049, 6317, 6597, 6889, 7194, 7512, 7845, 8192};
    // Тише -50 дБ от шкалы уровень не меряется: на паузе усиление стоит.
    constexpr uint32_t kGateMs = kAutoTargetMs / 1000u;
    // Первые 3 с средний квадрат - среднее с начала звука, потом
    // сглаживание: вверх за 16 блоков (93 мс), вниз за 32. Дальше - около 3 с.
    constexpr uint32_t kFastFrames  = 3u * kSampleRateHz;
    constexpr int64_t kFastRise     = 16;
    constexpr int64_t kFastFall     = 32;
    constexpr uint32_t kSlowShift   = 9;
    constexpr int32_t kMinLog       = -2 * 65536; // -12 дБ
    constexpr int32_t kMaxLog       = 3 * 65536;  // +18 дБ
    constexpr int32_t kUpPerFrame   = 1;          // 4 дБ/с
    constexpr int32_t kDownPerFrame = 6;          // 24 дБ/с
    // Начало трека: от 0 дБ. Рост медленный - в первых блоках только завязка
    // атаки, и усиление по ней ударило бы всем, что за ней.
    constexpr int32_t kFastUpPerFrame   = 3;  // 12 дБ/с
    constexpr int32_t kFastDownPerFrame = 49; // 200 дБ/с

    int64_t gain = kTrackGainUnity;
    if (auto_volume_) {
        // Мера уровня: к сигналу прибавлено 37/64 того, что выше ФНЧ первого
        // порядка на 1.5 кГц (доля 3/16 на отсчёт) - верх тяжелее на 4 дБ.
        uint64_t sum = 0;
        int32_t lpl  = level_lp_l_;
        int32_t lpr  = level_lp_r_;
        for (uint32_t i = 0; i < n_frames; ++i) {
            const int32_t l   = mix_l_[i] >> kMixFracBits;
            const int32_t r   = mix_r_[i] >> kMixFracBits;
            lpl              += ((l - lpl) * 3) >> 4;
            lpr              += ((r - lpr) * 3) >> 4;
            const int64_t wl  = l + (((l - lpl) * 37) >> 6);
            const int64_t wr  = r + (((r - lpr) * 37) >> 6);
            sum              += static_cast<uint64_t>(wl * wl + wr * wr);
        }
        level_lp_l_       = lpl;
        level_lp_r_       = lpr;
        const uint64_t ms = sum / (2u * n_frames);
        if (ms >= kGateMs) {
            const bool fast    = rendered_frames_ < kFastFrames;
            const int64_t in   = static_cast<int64_t>(ms > 0xffffffffu ? 0xffffffffu : ms);
            const int64_t diff = in - static_cast<int64_t>(level_ms_);
            const int64_t span = diff > 0 ? kFastRise : kFastFall;
            if (level_blocks_ < kFastFall) ++level_blocks_;
            const int64_t level = level_ms_ + (fast ? diff / (level_blocks_ < span ? level_blocks_ : span) : diff >> kSlowShift);
            level_ms_           = static_cast<uint32_t>(level < 1 ? 1 : level);
            // Усиление - половина разности логарифмов квадратов.
            int32_t want        = (log2_fixed(kAutoTargetMs, 8) - log2_fixed(level_ms_, 8)) * 128;
            want                = want < kMinLog ? kMinLog : want > kMaxLog ? kMaxLog : want;
            const int32_t up    = (fast ? kFastUpPerFrame : kUpPerFrame) * static_cast<int32_t>(n_frames);
            const int32_t down  = (fast ? kFastDownPerFrame : kDownPerFrame) * static_cast<int32_t>(n_frames);
            auto_log_          += want > auto_log_ ? (want - auto_log_ < up ? want - auto_log_ : up) : -(auto_log_ - want < down ? auto_log_ - want : down);
        }
    } else if (auto_log_ != 0) {
        // AUTO выключили на ходу: усиление сходит к 0 дБ с теми же скоростями,
        // а не пропадает за кадр (ступенька до 18 дБ).
        const int32_t up   = kUpPerFrame * static_cast<int32_t>(n_frames);
        const int32_t down = kDownPerFrame * static_cast<int32_t>(n_frames);
        auto_log_          = auto_log_ > 0 ? (auto_log_ > down ? auto_log_ - down : 0) : (-auto_log_ > up ? auto_log_ + up : 0);
    }
    if (auto_volume_ || auto_log_ != 0) {
        // 2^(октавы): целая часть сдвигом, дробная - по таблице с шагом 1/16.
        const int32_t oct  = auto_log_ >> 16;
        const int32_t frac = auto_log_ & 0xffff;
        const int32_t i    = frac >> 12;
        const int32_t f    = frac & 0xfff;
        const int32_t m    = kExp[i] + (((kExp[i + 1] - kExp[i]) * f) >> 12);
        gain               = oct >= 0 ? static_cast<int64_t>(m) << oct : m >> -oct;
    }
    if (end_fade_ != 0 && end_frame_ != 0) {
        // Усиление на конец блока (rendered_frames_ уже включает его): доезд
        // ниже ведёт к нему от конца прошлого блока, кривая без задержки.
        const uint32_t at   = rendered_frames_;
        const uint32_t left = end_frame_ > at ? end_frame_ - at : 0;
        if (left < end_fade_) {
            const int64_t f = (static_cast<int64_t>(left) << 15) / end_fade_;
            gain            = (gain * ((f * f) >> 15)) >> 15;
        }
    }
    gain            = (gain * track_gain_) >> kTrackGainShift;
    const auto from = level_gain_;
    level_gain_     = static_cast<int32_t>(gain);
    if (gain == kTrackGainUnity && from == kTrackGainUnity) return;
    // Усиление меньше 2^20 (авторегулировка до 2^15, затухание только
    // уменьшает, трек до 65535 в Q12): int32, умножение кадра - один SMULL.
    static_assert((int64_t{kExp[16]} << (kMaxLog >> 16)) * 0xffff >> kTrackGainShift < (int64_t{1} << 20));
    const auto g = static_cast<int32_t>(gain);
    if (g != from) {
        // Смена усиления (громкость клиента, AUTO, затухание конца) - за блок
        // линейно от прошлого, а не ступенькой на границе блока.
        const int32_t step = (g - from) / static_cast<int32_t>(n_frames);
        int32_t gi         = from;
        for (uint32_t i = 0; i < n_frames; ++i, gi += step) {
            mix_l_[i] = static_cast<int32_t>((static_cast<int64_t>(mix_l_[i]) * gi) >> kTrackGainShift);
            mix_r_[i] = static_cast<int32_t>((static_cast<int64_t>(mix_r_[i]) * gi) >> kTrackGainShift);
        }
        return;
    }
    for (uint32_t i = 0; i < n_frames; ++i) {
        mix_l_[i] = static_cast<int32_t>((static_cast<int64_t>(mix_l_[i]) * g) >> kTrackGainShift);
        mix_r_[i] = static_cast<int32_t>((static_cast<int64_t>(mix_r_[i]) * g) >> kTrackGainShift);
    }
}

void MixBus::render(int16_t* dst_interleaved, uint32_t n_frames) {
    // Пауза или конец трека, затухание уже кончилось, или выход погашен
    // целиком: источники трека не зовём - позиция стоит. Счётчик кадров шины
    // тоже: по нему считается конец трека.
    const bool mute_done = muted_ && mute_pos_ == kFadeFrames;
    if (mute_done || ((paused_ || finished_) && fade_pos_ >= kFadeFrames)) {
        // Отметка - до тишины, а не после: наблюдателю нужно знать, что этот
        // проход источники уже не тронет, а не что он закончился.
        ++silent_renders_;
        // Под глушением затухание трека не исполняется - его просьба
        // (пауза, конец, снос) считается исполненной: иначе после снятия
        // глушения трек на миг зазвучит.
        if (mute_done && fade_dir_ > 0 && fade_pos_ != kFadeOff) fade_pos_ = kFadeFrames;
        std::memset(dst_interleaved, 0, n_frames * 2 * sizeof(int16_t));
        if (!mute_done && machine_count_ != 0) {
            add_machine(dst_interleaved, n_frames);
            if (mute_pos_ != kFadeOff) apply_fade(dst_interleaved, n_frames, mute_pos_, mute_dir_);
        }
        // Измерителю - тишина: иначе на экране стоит спектр последнего звука.
        if (meter_ != nullptr && meter_->enabled()) meter_->feed(dst_interleaved, n_frames);
        return;
    }
    // Конец трека: затухание начинается так, чтобы кончиться к кадру конца.
    if (end_frame_ != 0 && fade_pos_ == kFadeOff && rendered_frames_ + n_frames + kFadeFrames > end_frame_) {
        fade_pos_ = 0;
    }
    rendered_frames_ += n_frames;
    std::memset(mix_l_, 0, n_frames * sizeof(int32_t));
    std::memset(mix_r_, 0, n_frames * sizeof(int32_t));

    for (uint32_t i = 0; i < source_count_; ++i) {
        sources_[i]->render_add(sources_[i]->self, mix_l_, mix_r_, n_frames);
    }
    if (hp_a_q30_ != 0) apply_highpass(hp_, mix_l_, mix_r_, n_frames);
    if (auto_volume_ || auto_log_ != 0 || end_fade_ != 0 || track_gain_ != kTrackGainUnity || level_gain_ != kTrackGainUnity) apply_level(n_frames);

    if (limiter_) {
        // Лимитер работает в целых единицах: округление - до него, отдельным
        // проходом.
        for (uint32_t i = 0; i < n_frames; ++i) {
            mix_l_[i] = round_q24_8(mix_l_[i]);
            mix_r_[i] = round_q24_8(mix_r_[i]);
        }
        apply_limiter(n_frames);
        if (soft_clip_) {
            write_frames<Round::kDone, Clip::kSoft>(dst_interleaved, n_frames);
        } else {
            write_frames<Round::kDone, Clip::kHard>(dst_interleaved, n_frames);
        }
    } else if (soft_clip_) {
        write_frames<Round::kHere, Clip::kSoft>(dst_interleaved, n_frames);
    } else {
        write_frames<Round::kHere, Clip::kHard>(dst_interleaved, n_frames);
    }
    if (fade_pos_ != kFadeOff) apply_fade(dst_interleaved, n_frames, fade_pos_, fade_dir_);
    if (machine_count_ != 0) add_machine(dst_interleaved, n_frames);
    if (mute_pos_ != kFadeOff) apply_fade(dst_interleaved, n_frames, mute_pos_, mute_dir_);
    if (meter_ != nullptr && meter_->enabled()) meter_->feed(dst_interleaved, n_frames);
}

// Источники машины - поверх готового выхода трека, в тех же буферах сложения:
// трек их уже отдал. Своё состояние ФВЧ - живой AY однополярный. Ни звука, ни
// хвоста фильтра - проход сложения пропускается.
void MixBus::add_machine(int16_t* dst_interleaved, uint32_t n_frames) {
    std::memset(mix_l_, 0, n_frames * sizeof(int32_t));
    std::memset(mix_r_, 0, n_frames * sizeof(int32_t));
    for (uint32_t i = 0; i < machine_count_; ++i) {
        machine_[i]->render_add(machine_[i]->self, mix_l_, mix_r_, n_frames);
    }
    int32_t any = machine_hp_.x_l | machine_hp_.x_r | machine_hp_.y_l | machine_hp_.y_r;
    for (uint32_t i = 0; i < n_frames; ++i) {
        any |= mix_l_[i] | mix_r_[i];
    }
    if (any == 0) return;
    if (hp_a_q30_ != 0) apply_highpass(machine_hp_, mix_l_, mix_r_, n_frames);
    for (uint32_t i = 0; i < n_frames; ++i) {
        dst_interleaved[i * 2 + 0] = static_cast<int16_t>(util::sat_s16(dst_interleaved[i * 2 + 0] + round_q24_8(mix_l_[i])));
        dst_interleaved[i * 2 + 1] = static_cast<int16_t>(util::sat_s16(dst_interleaved[i * 2 + 1] + round_q24_8(mix_r_[i])));
    }
}

// Живые источники поверх готового буфера: трек в нём уже со своим уровнем,
// затуханием и глушением. Глушение живых - своим затуханием, по тому же
// флагу muted_; оно идёт и в тишине: снос трека ждёт его конца (faded()).
void MixBus::mix_live(int16_t* dst_interleaved, uint32_t n_frames) {
    if (live_count_ == 0) return;
    const bool muted = muted_;
    if (muted != live_muted_) {
        live_muted_    = muted;
        live_mute_dir_ = muted ? +1 : -1;
        if (live_mute_pos_ == kFadeOff) live_mute_pos_ = muted ? 0 : kFadeFrames;
    }
    if (live_muted_ && live_mute_pos_ == kFadeFrames) return;
    std::memset(live_l_, 0, n_frames * sizeof(int32_t));
    std::memset(live_r_, 0, n_frames * sizeof(int32_t));
    for (uint32_t i = 0; i < live_count_; ++i) {
        live_[i]->render_add(live_[i]->self, live_l_, live_r_, n_frames);
    }
    int32_t any = live_hp_.x_l | live_hp_.x_r | live_hp_.y_l | live_hp_.y_r;
    for (uint32_t i = 0; i < n_frames; ++i) {
        any |= live_l_[i] | live_r_[i];
    }
    uint32_t p     = live_mute_pos_;
    const int8_t d = live_mute_dir_;
    if (any != 0) {
        if (hp_a_q30_ != 0) apply_highpass(live_hp_, live_l_, live_r_, n_frames);
        for (uint32_t i = 0; dst_interleaved != nullptr && i < n_frames; ++i) {
            int32_t l = round_q24_8(live_l_[i]);
            int32_t r = round_q24_8(live_r_[i]);
            if (p != kFadeOff) {
                const int32_t g = fade_gain(p);
                // До умножения - в шкалу: сумма живых бывает выше двух шкал, и
                // l * g вышло бы за int32 (смена знака - щелчок).
                l = (util::sat_s16(l) * g) >> 15;
                r = (util::sat_s16(r) * g) >> 15;
                fade_step(p, d);
            }
            dst_interleaved[i * 2 + 0] = static_cast<int16_t>(util::sat_s16(dst_interleaved[i * 2 + 0] + l));
            dst_interleaved[i * 2 + 1] = static_cast<int16_t>(util::sat_s16(dst_interleaved[i * 2 + 1] + r));
        }
    }
    // Затухание не шагало по кадрам (тишина или нет выхода) - сдвиг на блок
    // разом, с тем же насыщением, что у fade_step.
    if (p == live_mute_pos_ && p != kFadeOff) {
        if (d > 0) {
            p = p + n_frames < kFadeFrames ? p + n_frames : kFadeFrames;
        } else {
            p = p > n_frames ? p - n_frames : 0u;
        }
    }
    // Нарастание дошло до полной громкости - затухания больше нет.
    if (d < 0 && p == 0) {
        p              = kFadeOff;
        live_mute_dir_ = +1;
    }
    live_mute_pos_ = p;
}

void MixBus::apply_master(int16_t* dst_interleaved, uint32_t n_frames) {
    const int32_t to   = master_gain_;
    const int32_t from = master_last_;
    if (dst_interleaved == nullptr || n_frames == 0 || (to == kTrackGainUnity && from == kTrackGainUnity)) return;
    master_last_            = static_cast<uint16_t>(to);
    constexpr int32_t kHalf = 1 << (kTrackGainShift - 1u);
    // Q24: разность усилений меньше 2^12, шаг в int32.
    const int32_t step = ((to - from) * 4096) / static_cast<int32_t>(n_frames);
    int32_t g          = to * 4096 - step * static_cast<int32_t>(n_frames);
    for (uint32_t i = 0; i < n_frames; ++i) {
        g                          += step;
        const int32_t q             = g >> 12;
        dst_interleaved[i * 2 + 0]  = static_cast<int16_t>((dst_interleaved[i * 2 + 0] * q + kHalf) >> kTrackGainShift);
        dst_interleaved[i * 2 + 1]  = static_cast<int16_t>((dst_interleaved[i * 2 + 1] * q + kHalf) >> kTrackGainShift);
    }
}

// Кривая x*x*(3-2x) от единицы к нулю за kFadeFrames кадров: без изломов
// на концах. Полка и разрывы уже посчитаны по кадрам до неё.
int32_t MixBus::fade_gain(uint32_t pos) {
    // t^2 (3K - 2t) при t = K равно K^3, и чтобы это дало ровно Q15, делить
    // надо на K^3/32768. Деление, а не сдвиг: K не степень двойки.
    constexpr int32_t kFadeDiv = static_cast<int32_t>(static_cast<uint64_t>(kFadeFrames) * kFadeFrames * kFadeFrames / 32768u);
    static_assert(static_cast<uint64_t>(kFadeDiv) * 32768u == static_cast<uint64_t>(kFadeFrames) * kFadeFrames * kFadeFrames,
                  "the cube of the fade length must divide by 2^15, otherwise the curve never reaches one");
    const int32_t t = pos < kFadeFrames ? static_cast<int32_t>(kFadeFrames - pos) : 0; // K..0
    return (t * t * (3 * static_cast<int32_t>(kFadeFrames) - 2 * t)) / kFadeDiv;       // Q15
}

void MixBus::apply_fade(int16_t* dst_interleaved, uint32_t n_frames, uint32_t& pos, int8_t& dir) {
    uint32_t p     = pos;
    const int8_t d = dir;
    for (uint32_t i = 0; i < n_frames; ++i) {
        const int32_t g            = fade_gain(p);
        dst_interleaved[i * 2 + 0] = static_cast<int16_t>((dst_interleaved[i * 2 + 0] * g) >> 15);
        dst_interleaved[i * 2 + 1] = static_cast<int16_t>((dst_interleaved[i * 2 + 1] * g) >> 15);
        fade_step(p, d);
    }
    // Нарастание дошло до полной громкости - затухания больше нет. Снимается
    // после буфера, а не в цикле: kFadeOff внутри дал бы нулевую кривую, и
    // остаток буфера ушёл бы в тишину.
    if (d < 0 && p == 0) {
        p   = kFadeOff;
        dir = +1;
    }
    pos = p;
}

} // namespace soundsinth::audio
