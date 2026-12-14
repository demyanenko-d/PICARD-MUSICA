// SPDX-License-Identifier: MIT
#pragma once

// Голос: рендерит один канал, читая резидентные страницы сэмпла в PSRAM;
// нерезидентный сэмпл не запускается. Raw8 и Dpcm8 (8-битная дельта
// 16-битных исходников) - байт на отсчёт, Raw16 - два; Raw8 и Raw16 читаются
// по индексу, Dpcm8 - только вперёд, поэтому петли только прямые (ping-pong
// разворачивается при упаковке, не поместившаяся в память играется прямой).

#include <cstdint>

#include "core/config.h"
#include "core/codec/dpcm8.h"
#include "core/voice/engine_defs.h"
#include "core/model/instrument.h"
#include "core/model/song.h"
#include "core/memory/psram_store.h"

namespace soundsinth::engine {

struct Voice {
    bool active = false;

    // --- Позиция в резидентной странице PSRAM ---
    soundsinth::model::ResidentEncoding resident_encoding = soundsinth::model::ResidentEncoding::Raw8;
    uint16_t first_page  = memory::kPageChainEnd; // начало цепочки, нужно для перезапуска на петле
    uint16_t page        = memory::kPageChainEnd;
    uint16_t byte_offset = 0;
    codec::dpcm8::Dpcm8State dpcm_state; // только при resident_encoding == Dpcm8

    // Кэша чтения на голос нет: на 64 и 256 байт он медленнее прямого чтения
    // через psram_page_ptr() (хуже распределение регистров декодера).

    // --- Позиция в исходном потоке сэмпла, в отсчётах ---
    uint32_t decoded_count = 0; // сколько исходных отсчётов уже декодировано (индекс следующего)
    // Кэш питча: период или позиция питча и c5_speed (pitch_memo_c5), по
    // которым посчитан step. Оба поля стоят там, где не сдвигают поля цикла
    // рендера.
    int32_t pitch_memo = 0;

    // --- Петля (SampleDescriptor::loop_*, только прямая) ---
    bool loop_enabled = false;
    bool hermite      = false; // эрмитова интерполяция; здесь - в месте выравнивания
    bool steps        = false; // лесенка Paula, только Raw8; там же
    // Голос канала эмулятора чипа: отсчёты 1:1 из буфера канала (номер -
    // stream_channel), без PSRAM и интерполяции. Там же.
    bool stream         = false;
    uint32_t loop_start = 0;
    uint32_t loop_end   = 0; // конец петли; у незацикленного - длина сэмпла, на ней голос гаснет
    // Позиция декодера на отсчёте loop_start; ставится один раз на петлю.
    bool loop_checkpoint_captured = false;
    codec::dpcm8::Dpcm8State loop_checkpoint_dpcm_state; // только при resident_encoding == Dpcm8
    uint16_t loop_checkpoint_page        = memory::kPageChainEnd;
    uint16_t loop_checkpoint_byte_offset = 0;

    // --- Интерполяция между соседними исходными отсчётами ---
    // Линейная - между prev_sample и next_sample.
    //
    // Эрмитова (hermite, kQuirkHermiteInterpolation) - по четырём точкам
    // oldest, older, prev, next между older и prev, то есть с задержкой на
    // один родной отсчёт. Упреждения нет: декодер, петли и конец сэмпла те
    // же, что у линейной, окно само проходит через стык петли. Только Raw8
    // и Dpcm8.
    int16_t prev_sample    = 0;
    int16_t next_sample    = 0;
    int16_t older_sample   = 0; // только hermite: отсчёт до prev_sample
    int16_t oldest_sample  = 0; // только hermite: отсчёт до older_sample
    uint32_t pitch_memo_c5 = 0; // c5_speed кэша питча, 0 - кэша нет
    uint32_t frac_pos      = 0; // Q16.16, всегда в [0, 0x10000)
    uint32_t step          = 0; // Q16.16, прирост frac_pos за выходной отсчёт (питч)

    // Номер канала эмулятора у голоса stream: цепочки страниц у него нет, номер
    // лежит в first_page.
    uint16_t stream_channel() const { return first_page; }
    void set_stream_channel(uint16_t channel) { first_page = channel; }
};
// 96 слотов: каждые 4 байта Voice - 384 байта SRAM.
static_assert(sizeof(Voice) == 60, "Voice: fields were reordered or added - recompute the layout");

// Эрмитова интерполяция этого сэмпла: у Raw16 её нет, он играет линейно.
inline bool voice_hermite([[maybe_unused]] const soundsinth::model::SampleDescriptor& sample, [[maybe_unused]] soundsinth::model::QuirkFlags quirks) {
#if SOUNDSINTH_INTERP_HERMITE
    return (quirks & soundsinth::model::kQuirkHermiteInterpolation) != 0 && sample.resident_encoding != soundsinth::model::ResidentEncoding::Raw16;
#else
    return false;
#endif
}

struct TriggerStart {
    bool sounds     = false;
    bool loop_ok    = false;
    bool steps      = false; // лесенка Paula (kQuirkPaulaSteps у сэмпла Raw8)
    uint32_t offset = 0;     // отсчёт начала, уже с правилами формата
};
// Исход запуска ноты без голоса: звучит ли она, с какого отсчёта, годна ли петля.
TriggerStart voice_trigger_start(const soundsinth::model::SampleDescriptor& sample, uint16_t first_page, uint32_t start_offset,
                                 soundsinth::model::QuirkFlags quirks);

// Запуск голоса по уже разобранному началу ноты: отсчёт, годность петли и
// интерполяция посчитаны вызывающим (voice_trigger_start, voice_hermite).
// Шаг не считается - его ставит высота того же тика.
void voice_trigger_prepared(Voice& voice, memory::PsramStore& psram, const soundsinth::model::SampleDescriptor& sample, uint16_t first_page,
                            uint16_t checkpoint_first_page, const TriggerStart& start, bool hermite);

// Запуск голоса с нуля: позиция start_offset (в отсчётах файла, у
// прореженного сэмпла вдвое меньше), первые отсчёты окна и при set_step -
// шаг по ноте. Пустой, нерезидентный сэмпл и смещение за концом без квирков
// IT - голос не запускается. checkpoint_first_page нужен только Dpcm8 при
// start_offset > 0, без него - линейный проход. Движок set_step не просит:
// высоту выставляет синхронизация того же тика, до рендера.
void voice_trigger(Voice& voice, memory::PsramStore& psram, const soundsinth::model::SampleDescriptor& sample, uint16_t first_page, uint8_t note,
                   soundsinth::model::FrequencyModel frequency_model, uint32_t start_offset = 0, soundsinth::model::QuirkFlags quirks = 0,
                   uint16_t checkpoint_first_page = memory::kPageChainEnd, bool set_step = true);

// Перевод голоса с петли удержания на обычную (Note-Off, IT): параметры -
// из Song::SusRelease, у незацикленного loop_end - конец данных. Позиция не
// трогается. Dpcm8 позади новой точки петли ставит её по цепочке
// контрольных точек сразу; без цепочки петля снимается.
void voice_release_sustain(Voice& voice, memory::PsramStore& psram, uint32_t loop_start, uint32_t loop_end, bool loop_enabled, uint16_t checkpoint_first_page);

// Шаг Q16.16 по периоду Amiga или позиции питча Linear (1/64 полутона) и
// c5_speed; каждый вызов - в pitch_recalcs.
uint32_t voice_step_amiga(uint16_t period, uint32_t c5_speed);
uint32_t voice_step_linear(int32_t amount_units, uint32_t c5_speed);

// Шаг и кэш питча голоса. Не встраиваются, лежат во флеше: зовутся только при
// сдвиге питча.
void voice_recompute_amiga_step(Voice& voice, uint16_t period, uint32_t c5_speed);
void voice_recompute_linear_step(Voice& voice, int32_t amount_units, uint32_t c5_speed);

// Шаг из периода Amiga без перезапуска и сброса позиции и фазы интерполяции.
// Тот же вход (кэш питча) или неактивный голос - ничего не делает. Для
// Linear - voice_set_linear_pitch.
inline void voice_set_amiga_period(Voice& voice, uint16_t period, uint32_t c5_speed) {
    if (!voice.active) return; // нечего двигать
    if (voice.pitch_memo == period && voice.pitch_memo_c5 == c5_speed) return;
    voice_recompute_amiga_step(voice, period, c5_speed);
}

// То же для Linear: amount_units - смещение от опорной ноты в 1/64 полутона.
inline void voice_set_linear_pitch(Voice& voice, int32_t amount_units, uint32_t c5_speed) {
    if (!voice.active) return;
    if (voice.pitch_memo == amount_units && voice.pitch_memo_c5 == c5_speed) return;
    voice_recompute_linear_step(voice, amount_units, c5_speed);
}

// Рендерит до n_frames моно-отсчётов int16 без громкости (её накладывает
// сведение) в out; возвращает число отрендеренных. У
// незацикленного сэмпла может быть меньше n_frames: сэмпл кончился,
// voice.active = false. У зацикленного всегда n_frames, пока голос не
// остановят извне.
uint32_t voice_render(Voice& voice, memory::PsramStore& psram, int16_t* out, uint32_t n_frames);

// Без интерполяции, лесенкой: родной отсчёт держится до следующего, как у
// Paula Амиги. Только рендер на ПК: на плате три лишних варианта прохода
// заняли бы SRAM.
#if SOUNDSINTH_INTERP_HOLD
void voice_set_hold_render(bool on);
#endif

// Диагностические счётчики голоса с последнего сброса: декоды пишет рендер,
// пересчёты шага - тик.
struct VoiceDebugCounters {
    // Вызовы декодера: сколько раз понадобился новый исходный отсчёт (шаг
    // пересёк границу, а не каждый voice_render()). В прошивке -
    // decode_per_1k_vs, декодов на 1000 голос-отсчётов: знаменатель для
    // роста ns_per_voice_sample.
    uint32_t decode_calls;
    // Из них - не попавшие в интерполяцию: на высоком питче нужны только
    // последние два (у эрмитовой - четыре), остальные - ради позиции и
    // предсказателя Dpcm8.
    uint32_t discarded_dpcm8;
    uint32_t discarded_direct;
    // Прыжки прямых кодеков: обходят decode_and_advance() и в decode_calls
    // не видны.
    uint32_t direct_jumps;
    // Сколько раз step_from_double() прижала шаг к kMaxStepF. Должно быть 0.
    uint32_t step_clamps;
    // Пересчёты шага: кэш питча не совпал, дошло до pow и деления.
    uint32_t pitch_recalcs;
};

VoiceDebugCounters voice_debug_counters();

// Обнуляет счётчики. Зовётся при старте трека вместе со знаменателем
// decode_per_1k_vs: без сброса на втором треке отношение доходит до 48
// миллионов.
void voice_reset_debug_counters();

} // namespace soundsinth::engine
