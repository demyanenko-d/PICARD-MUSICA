// SPDX-License-Identifier: MIT
#include "core/voice/voice_link.h"

#include "platform/hot_path.h"

#include "core/voice/opl_voices.h"

namespace soundsinth::engine {

// Одно тело на все места вызова; тик зовёт его из SRAM.
SOUNDSINTH_HOT_PATH_ATTR("voice_link_push")
void VoiceLink::push(const VoiceCommand& cmd) {
    flush_pending_list(); // порядок команд - как у вызовов
    push_raw(cmd);
}

// Команды, которые случаются на ноте и на тике, а не на каждый голос: тела
// во флеше, чтобы не раздувать горячие функции тика в SRAM.
void VoiceLink::trigger(uint8_t slot, const soundsinth::model::SampleDescriptor& sample, uint16_t first_page, uint32_t start_offset,
                        soundsinth::model::QuirkFlags quirks, uint16_t checkpoint_first_page) {
    // Начало ноты разбирает тик: вниз уходит отсчёт, годность петли и
    // интерполяция, а не квирки формата. Нота может и не зазвучать.
    const TriggerStart start = voice_trigger_start(sample, first_page, start_offset, quirks);
    // Голос собирается заново: шаг ему поставит высота этого же тика.
    restart_[slot] = true;
    // Модель звучания: начальное состояние ровно как у voice_trigger_prepared -
    // петля и её границы, позиция после подготовки интерполяции (один отсчёт,
    // второй - если сэмпл не кончился), дробная часть с нуля.
    sounding_[slot] = start.sounds;
    sustain_[slot]  = start.sounds && start.loop_ok && sample.sus_loop;
    if (start.sounds) {
        sounding_loop_[slot]       = start.loop_ok;
        sounding_loop_start_[slot] = sample.loop_start;
        sounding_loop_end_[slot]   = start.loop_ok ? sample.loop_end : sample.length_samples;
        sounding_decoded_[slot]    = decoded_after_prime(start.offset, start.loop_ok, sample.loop_start, sounding_loop_end_[slot], sample.length_samples);
        sounding_frac_[slot]       = 0;
    }
    enc_[slot] = sample.resident_encoding;
    // Повтор той же высоты на слоте (ударные, бас) - без пересчёта шага: pow
    // у Linear, 64-битное деление у Amiga. Незвучащему голосу шаг не нужен.
    if (start.sounds) {
        pitch_memo_c5_[slot] |= kStepResend;
    } else {
        step_[slot]          = 0;
        pitch_memo_[slot]    = 0;
        pitch_memo_c5_[slot] = 0;
    }

    VoiceCommand cmd{VoiceOp::Trigger, slot, 0, 0, {}};
    if (start.sounds) cmd.flags |= kTriggerSounds;
    if (start.loop_ok) cmd.flags |= kTriggerLoop;
    if (voice_hermite(sample, quirks)) cmd.flags |= kTriggerHermite;
    if (start.steps) cmd.flags |= kTriggerSteps;
    cmd.u.trig.sample                = &sample;
    cmd.u.trig.offset                = start.offset;
    cmd.u.trig.first_page            = first_page;
    cmd.u.trig.checkpoint_first_page = checkpoint_first_page;
    push(cmd);
}

void VoiceLink::swap_sample(uint8_t slot, bool from_decimated, const soundsinth::model::SampleDescriptor& sample, uint16_t first_page,
                            soundsinth::model::QuirkFlags quirks, uint16_t checkpoint_first_page, bool wrap_loop) {
    if (!sounding_[slot]) return; // голоса нет - подменять нечего
    // Позиция - отсчёт prev_sample окна интерполяции: счётчик декодера
    // опережает его на два. В отсчётах файла: прореженный сэмпл вдвое короче.
    const uint32_t decoded = sounding_decoded_[slot];
    uint32_t pos           = decoded >= 2u ? decoded - 2u : 0u;
    if (from_decimated) pos *= 2u;
    if (sample.decimated) pos /= 2u;
    const bool loop_ok = sample.loop_enabled && sample.loop_start < sample.loop_end && sample.loop_end <= sample.length_samples;
    if (loop_ok && wrap_loop && pos >= sample.loop_end) pos = (pos - sample.loop_start) % (sample.loop_end - sample.loop_start) + sample.loop_start;
    // За концом нового сэмпла голос гаснет: правила смещения формата
    // (перезапуск с начала у IT) к подмене не относятся.
    TriggerStart start{};
    if (pos < (loop_ok ? sample.loop_end : sample.length_samples)) start = voice_trigger_start(sample, first_page, sample.decimated ? pos * 2u : pos, quirks);
    if (!start.sounds) {
        fade(slot);
        stop(slot);
        return;
    }
    // Модель звучания - как у trigger, но дробная часть и шаг прежние.
    sustain_[slot]             = start.loop_ok && sample.sus_loop;
    sounding_loop_[slot]       = start.loop_ok;
    sounding_loop_start_[slot] = sample.loop_start;
    sounding_loop_end_[slot]   = start.loop_ok ? sample.loop_end : sample.length_samples;
    sounding_decoded_[slot]    = decoded_after_prime(start.offset, start.loop_ok, sample.loop_start, sounding_loop_end_[slot], sample.length_samples);
    enc_[slot]                 = sample.resident_encoding;

    VoiceCommand cmd{VoiceOp::Swap, slot, 0, kTriggerSounds, {}};
    if (start.loop_ok) cmd.flags |= kTriggerLoop;
    if (voice_hermite(sample, quirks)) cmd.flags |= kTriggerHermite;
    if (start.steps) cmd.flags |= kTriggerSteps;
    cmd.u.trig.sample                = &sample;
    cmd.u.trig.offset                = start.offset;
    cmd.u.trig.first_page            = first_page;
    cmd.u.trig.checkpoint_first_page = checkpoint_first_page;
    push(cmd);
}

void VoiceLink::move(uint8_t from, uint8_t to) {
    // Слот-приёмник гасит своё последнее значение; гашение идёт параллельно
    // приехавшему голосу, дальше состояние и сглаживание переезжают целиком.
    model_tail(to);
    filter_on_[to] = filter_on_[from]; // фильтр переезжает вместе с голосом
    loudness_[to]  = loudness_[from];  // по ней арбитр выбирает слот для кражи на этом же тике
    restart_[to]   = false;            // переехавший голос уже разогнан, как и у микшера
    // Голос переезжает целиком - вместе с моделью его звучания.
    sounding_[to]            = sounding_[from];
    sounding_frac_[to]       = sounding_frac_[from];
    sounding_decoded_[to]    = sounding_decoded_[from];
    sounding_loop_[to]       = sounding_loop_[from];
    sounding_loop_start_[to] = sounding_loop_start_[from];
    sounding_loop_end_[to]   = sounding_loop_end_[from];
    sustain_[to]             = sustain_[from];
    // Исходный слот не гасится: микшер копирует голос, а не переносит, и
    // voices[from] остаётся звучащим до следующего запуска на этом слоте.
    step_[to]          = step_[from];
    enc_[to]           = enc_[from];
    pitch_memo_[to]    = pitch_memo_[from];
    pitch_memo_c5_[to] = pitch_memo_c5_[from];
    VoiceCommand cmd{VoiceOp::Move, from, to, 0, {}};
    push(cmd);
}

void VoiceLink::fade_before_missing(uint8_t slot) {
    model_tail(slot);
    send(VoiceOp::FadeBeforeMissing, slot);
}

void VoiceLink::release_sustain(uint8_t slot, uint32_t loop_start, uint32_t loop_end, bool loop_enabled, uint16_t checkpoint_first_page) {
    if (!sustain_[slot]) return;
    sustain_[slot] = false;
    // Модель звучания: позиция остаётся, меняется только петля. Незацикленный
    // дальше кончится по loop_end - он и есть конец данных.
    if (sounding_[slot]) {
        sounding_loop_[slot]       = loop_enabled;
        sounding_loop_start_[slot] = loop_start;
        sounding_loop_end_[slot]   = loop_end;
    }
    VoiceCommand cmd{VoiceOp::ReleaseSustain, slot, 0, static_cast<uint8_t>(loop_enabled ? 1 : 0), {}};
    cmd.u.sustain.loop_start            = loop_start;
    cmd.u.sustain.loop_end              = loop_end;
    cmd.u.sustain.checkpoint_first_page = checkpoint_first_page;
    push(cmd);
}

void VoiceLink::fade_stopped(bool wave_tail) {
    for (uint32_t k = 0; k < list_count_; ++k) {
        const uint8_t idx = list_[k];
        if (sounding_[idx]) continue;
        // Волновое гашение начинается только здесь и только у снятого голоса,
        // на котором не идёт другое гашение: у доигравшего сэмпла продолжать
        // нечего, и его последнее значение уже заморожено.
        if (wave_tail && tail_frames_[idx] == 0) {
            model_wave_tail(idx);
        } else {
            model_tail(idx);
        }
    }
    VoiceCommand cmd{VoiceOp::FadeStopped, 0, 0, static_cast<uint8_t>(wave_tail ? 1 : 0), {}};
    push(cmd);
}

void VoiceLink::set_filter(uint8_t slot, const FilterCoeffs& c) {
    filter_on_[slot] = c.active();
    VoiceCommand cmd{VoiceOp::SetFilter, slot, 0, 0, {}};
    cmd.u.filter.a0 = c.a0;
    cmd.u.filter.b0 = c.b0;
    cmd.u.filter.b1 = c.b1;
    push(cmd);
}

// Звуковая сторона кольца: команды тика - в состояние голосов. Порядок -
// строго как их положили: гашение снятых читает список прошлого тика, а
// список этого тика приходит после него.
SOUNDSINTH_HOT_PATH_ATTR("vl_flush")
SOUNDSINTH_NOINLINE void VoiceLink::flush() {
    VoiceMixer& mixer         = *mixer_;
    memory::PsramStore& psram = *psram_;
    queue_.drain([&](const VoiceCommand& cmd) {
        switch (cmd.op) {
            case VoiceOp::Stop:
                mixer.stop(cmd.slot);
                break;
            case VoiceOp::Trigger:
            case VoiceOp::Swap: {
                TriggerStart start;
                start.sounds       = (cmd.flags & kTriggerSounds) != 0;
                start.loop_ok      = (cmd.flags & kTriggerLoop) != 0;
                start.steps        = (cmd.flags & kTriggerSteps) != 0;
                start.offset       = cmd.u.trig.offset;
                const bool hermite = (cmd.flags & kTriggerHermite) != 0;
                if (cmd.op == VoiceOp::Trigger) {
                    mixer.trigger(cmd.slot, psram, *cmd.u.trig.sample, cmd.u.trig.first_page, cmd.u.trig.checkpoint_first_page, start, hermite);
                } else {
                    mixer.swap(cmd.slot, psram, *cmd.u.trig.sample, cmd.u.trig.first_page, cmd.u.trig.checkpoint_first_page, start, hermite);
                }
                break;
            }
            case VoiceOp::SetStep:
                mixer.set_step(cmd.slot, cmd.u.step.value);
                break;
            case VoiceOp::FadeBeforeMissing:
                mixer.fade_before_missing(cmd.slot);
                break;
            case VoiceOp::ReleaseSustain:
                voice_release_sustain(mixer.voices[cmd.slot], psram, cmd.u.sustain.loop_start, cmd.u.sustain.loop_end, cmd.flags != 0,
                                      static_cast<uint16_t>(cmd.u.sustain.checkpoint_first_page));
                break;
            case VoiceOp::Move:
                mixer.move(cmd.slot, cmd.arg);
                break;
            case VoiceOp::Fade:
                mixer.fade(cmd.slot);
                break;
            case VoiceOp::FadeStopped:
                mixer.fade_stopped(cmd.flags != 0);
                break;
            case VoiceOp::SetGains:
                mixer.set_gains(cmd.slot, cmd.u.gains.l, cmd.u.gains.r);
                break;
            case VoiceOp::SetGainsRamp:
                mixer.set_gains(cmd.slot, cmd.u.gains.l, cmd.u.gains.r);
                mixer.ramp_to_gains(cmd.slot, cmd.flags != 0);
                break;
            case VoiceOp::FilterOff:
                mixer.filter_off(cmd.slot);
                break;
            case VoiceOp::SetFilter: {
                FilterCoeffs c;
                c.a0 = cmd.u.filter.a0;
                c.b0 = cmd.u.filter.b0;
                c.b1 = cmd.u.filter.b1;
                mixer.set_filter(cmd.slot, c);
                break;
            }
            case VoiceOp::SetRoute:
                mixer.set_route(cmd.slot, cmd.flags != 0, cmd.arg, static_cast<uint8_t>(cmd.u.route.sends & 0xff),
                                static_cast<uint8_t>(cmd.u.route.sends >> 8));
                break;
            case VoiceOp::ListClear:
                mixer.list_clear();
                break;
            case VoiceOp::ListPush:
                for (uint32_t k = 0; k < cmd.arg; ++k) {
                    mixer.list_push(cmd.u.slots[k]);
                }
                break;
            case VoiceOp::ListRemoveAt:
                mixer.list_remove_at(cmd.arg);
                break;
            case VoiceOp::OplWrite:
                mixer.opl->write(cmd.slot, cmd.u.slots, cmd.arg);
                break;
        }
    });
}

} // namespace soundsinth::engine
