// SPDX-License-Identifier: MIT
#include "core/sequencer/voice_arbiter.h"

#include "platform/hot_path.h"

#include "core/voice/engine_defs.h"
#include "core/sequencer/envelope_gain.h"

namespace soundsinth::engine {

namespace {

// Ярусы жертвы сброса по возрастанию ценности для слушателя. Ярус решает
// всё: голос хвоста уходит раньше любого живого, каким бы дорогим тот ни
// был, иначе резалась бы мелодия при гаснущих фоновых голосах.
enum class CullTier : int32_t {
    NnaTail,   // фоновый голос NNA: нота отпущена, пропажа наименее заметна
    QuietLive, // тихий живой голос: подкладка, эхо
    MainLive,  // основной живой голос: мелодия, бас - только когда больше нечего
    None,      // жертвы нет
};

} // namespace

uint8_t VoiceArbiter::pick_slot(int32_t killed) const {
    // У .mid слоты, где ещё гаснет снятый голос (в том числе только что снятый
    // фоновый голос этого канала), берутся последними: перезапись оборвала бы
    // волновое гашение. Среди занятых - самый тихий (при равенстве - меньший
    // alloc_seq) по усилениям прошлого тика: в них все множители громкости,
    // как nRealVolume у OpenMPT (GetNNAChannel), у .mid - огибающая в амплитуде.
    int32_t target    = -1;
    int32_t busy_tail = -1;
    for (uint8_t i = 0; i < kPool; ++i) {
        if (slots_[i].active) continue;
        if (wave_tail_ && (i == killed || link_->fading(static_cast<uint8_t>(channel_count_ + i)))) {
            if (busy_tail < 0) busy_tail = i;
            continue;
        }
        target = i;
        break;
    }
    if (target < 0) target = busy_tail;
    if (target < 0) {
        int64_t best_loudness = 0;
        uint32_t best_seq     = 0;
        for (uint8_t i = 0; i < kPool; ++i) {
            const int64_t loudness = link_->loudness(static_cast<uint8_t>(channel_count_ + i));
            if (target < 0 || loudness < best_loudness || (loudness == best_loudness && slots_[i].alloc_seq < best_seq)) {
                target        = i;
                best_loudness = loudness;
                best_seq      = slots_[i].alloc_seq;
            }
        }
    }
    return static_cast<uint8_t>(target);
}

uint8_t VoiceArbiter::to_background(uint8_t channel) {
    // Трекеры: хвостов на канал сколько угодно, как у OpenMPT; наложение
    // частых нот с nna != Cut - часть звука. При полном пуле pick_slot
    // отбирает самый тихий слот. У .mid (wave_tail_) - не больше одного
    // хвоста на канал: повтор клавиши иначе забивает пул.
    int32_t killed = -1;
    for (uint8_t i = 0; wave_tail_ && i < kPool; ++i) {
        if (slots_[i].active && slots_[i].origin_channel == channel) {
            stop_slot(static_cast<uint8_t>(channel_count_ + i));
            killed = i;
            break; // больше одного не бывает - это и поддерживается проверкой
        }
    }

    const uint8_t slot = pick_slot(killed);
    if (slots_[slot].active) ++steals_; // пул полон - слот отобран у звучащего
    const uint8_t bg = static_cast<uint8_t>(channel_count_ + slot);
    channels_[bg]    = channels_[channel];
    link_->move(channel, bg);
    slots_[slot] = SlotInfo{true, channel, ++alloc_seq_counter_};
    return bg;
}

// Не успевает рендер - DMA повторяет прошлый буфер, заикается вся музыка.
// Спуск - по величине перегруза: один голос на SOUNDSINTH_VOICE_CULL_STEP_PCT
// загрузки сверх порога, столько он примерно и стоит. Подъём остаётся
// медленным: мерцание полифонии на слух хуже ровно уменьшенной.
SOUNDSINTH_HOT_PATH_ATTR("va_update_budget")
void VoiceArbiter::update_budget(uint32_t load_q8) {
    const uint8_t top = filter_top_;
    filter_top_       = 0;
    if (!cull_enabled_) return;
    constexpr uint32_t kHighQ8 = pct_to_q8(SOUNDSINTH_VOICE_CULL_HIGH_PCT);
    constexpr uint32_t kLowQ8  = pct_to_q8(SOUNDSINTH_VOICE_CULL_LOW_PCT);
    constexpr uint8_t kMin     = static_cast<uint8_t>(SOUNDSINTH_VOICE_CULL_MIN_VOICES);
    constexpr uint32_t kStepQ8 = pct_to_q8(SOUNDSINTH_VOICE_CULL_STEP_PCT);

    if (load_q8 > kHighQ8 && top > SOUNDSINTH_FILTER_SHED_FLOOR) {
        // Сначала фильтры каналов; рендер уже не успевает - и голоса тоже.
        filter_limit_      = static_cast<uint8_t>(top - 1u);
        budget_rise_ticks_ = 0;
        if (load_q8 < pct_to_q8(100)) return;
    }
    if (load_q8 > kHighQ8) {
        budget_            = voice_budget_after_overload(budget_, load_q8, kHighQ8, kMin, kStepQ8, SOUNDSINTH_VOICE_CULL_MAX_STEP);
        budget_rise_ticks_ = 0; // перегрузка обнуляет накопленное разрешение подняться
    } else if (load_q8 < kLowQ8) {
        if (++budget_rise_ticks_ >= SOUNDSINTH_VOICE_CULL_RISE_TICKS) {
            budget_rise_ticks_ = 0;
            // Фильтры - когда голосам места уже хватает.
            const bool voices_fit = static_cast<uint32_t>(link_->list_size()) < budget_;
            if (budget_ < SOUNDSINTH_MAX_VOICES) ++budget_;
            if (voices_fit && filter_limit_ < kFilterCutoffOpen) {
                const uint32_t up = filter_limit_ + SOUNDSINTH_FILTER_RISE_STEP;
                filter_limit_     = static_cast<uint8_t>(up < kFilterCutoffOpen ? up : kFilterCutoffOpen);
            }
        }
    }
}

// Громкость - |mix_gain_l| + |mix_gain_r| (модуль из-за surround), в ней все
// множители и панорама. Погашенный голос уходит из списка и гаснет от
// последнего значения за длину сглаживания.
SOUNDSINTH_HOT_PATH_ATTR("va_cull_over_budget")
void VoiceArbiter::cull_over_budget() {
    if (!cull_enabled_) return;

    // Слоты с волновым гашением в списке тика не лежат, но читают сэмпл и
    // стоят как живые голоса, поэтому входят в потолок наравне с ними.
    // Замороженные хвосты не в счёт - против бюджета они ничего не весят.
    // Считается раз: за время сброса хвосты не кончаются. Волновое гашение -
    // только у .mid, у трекеров проход по 96 слотам дал бы 0.
    const uint8_t fading = wave_tail_ ? link_->fading_count() : 0;

    // Порог "тихого" живого голоса - доля самого громкого живого. Меняется
    // только после сброса голоса яруса MainLive: хвост NNA в максимум не
    // входит, тихий живой максимумом не бывает (или максимум и так 0).
    int64_t loudest_live = 0;
    bool loudest_stale   = true;
    const uint8_t live   = channel_count_; // слоты от него - хвосты NNA
    while (static_cast<uint16_t>(link_->list_size()) + fading > budget_) {
        if (loudest_stale) {
            loudest_live = 0;
            for (uint8_t k = 0; k < link_->list_size(); ++k) {
                const uint8_t idx = link_->list_at(k);
                if (!link_->playing(idx) || idx >= live) continue;
                const int64_t l = link_->loudness(idx);
                if (l > loudest_live) loudest_live = l;
            }
        }
        const int64_t quiet_limit = (loudest_live * SOUNDSINTH_VOICE_CULL_QUIET_NUM) / SOUNDSINTH_VOICE_CULL_QUIET_DEN;

        int32_t victim_k         = -1;
        CullTier victim_tier     = CullTier::None;
        uint32_t victim_cost     = 0;
        uint32_t victim_loudness = 0;

        for (uint8_t k = 0; k < link_->list_size(); ++k) {
            const uint8_t idx = link_->list_at(k);
            if (!link_->playing(idx)) continue; // уже гаснет

            const int64_t loudness = link_->loudness(idx); // |l| + |r| из int32, не отрицательна
            const CullTier tier    = (idx >= live) ? CullTier::NnaTail : (loudness <= quiet_limit) ? CullTier::QuietLive : CullTier::MainLive;
            const uint32_t cost    = link_->cost_ns(idx);

            bool better = false;
            if (victim_k < 0 || tier < victim_tier) {
                better = true;
            } else if (tier == victim_tier) {
                // Внутри яруса - худшее отношение цены к громкости: cost/loudness больше -
                // голос дороже или тише. Перекрёстное умножение вместо деления, +1 у
                // громкости страхует от нуля. Множители в 32 битах: цена до 2^16,
                // громкость + 1 до 2^31 - два umull без выгрузки в стек.
                better = static_cast<uint64_t>(cost) * (victim_loudness + 1u) > static_cast<uint64_t>(victim_cost) * (static_cast<uint32_t>(loudness) + 1u);
            }
            if (better) {
                victim_k        = k;
                victim_tier     = tier;
                victim_cost     = cost;
                victim_loudness = static_cast<uint32_t>(loudness);
            }
        }
        if (victim_k < 0) break; // все оставшиеся уже гаснут

        const uint8_t idx = link_->list_at(static_cast<uint8_t>(victim_k));
        link_->fade(idx);
        stop_slot(idx);
        link_->list_remove_at(static_cast<uint8_t>(victim_k));
        ++culled_;
        loudest_stale = victim_tier == CullTier::MainLive;
    }
}

} // namespace soundsinth::engine
