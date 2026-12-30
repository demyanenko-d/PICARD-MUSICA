// SPDX-License-Identifier: MIT
#pragma once

// Диспетчер эффектов: разбор строки и потиковые эффекты поверх секвенсора.
// Работает только с ChannelState и PlayState; Voice, PSRAM и TrackerEngine не
// видит.

#include <cstdint>

#include "core/sequencer/channel_state.h"
#include "core/sequencer/sequencer.h"
#include "core/model/amiga_period.h"
#include "core/model/quirks.h"
#include "core/model/song.h"

namespace soundsinth::engine {

// Нижний срез фильтра для ноты MIDI (Song::filter_follows_note): основной тон
// с запасом SOUNDSINTH_MIDI_FILTER_NOTE_MARGIN (24 деления шкалы IT - октава).
// Срез в герцах 110 * 2^(0.25 + c/U), U - делений на октаву
// (Song::filter_units_per_octave, у .mid 16), нота n звучит на
// 440 * 2^((n-69)/12), отсюда c = U*(n-48)/12.
constexpr int32_t note_cutoff_floor(uint8_t note, int32_t units_per_octave) {
    return units_per_octave * (static_cast<int32_t>(note) - 48) / 12 +
           SOUNDSINTH_MIDI_FILTER_NOTE_MARGIN * units_per_octave / soundsinth::model::kFilterUnitsIt;
}

// NNA: зовётся перед тем, как Note-Trigger перезапишет канал
// новой нотой, пока в нём старый голос.
using NnaTriggerCallback = void (*)(void* user, uint8_t channel, uint16_t new_instrument_1based, uint16_t new_sample_index, uint8_t new_resolved_note);
// Голос канала ещё играет сэмпл (незацикленный не доиграл).
using VoicePlayingFn = bool (*)(void* user, uint8_t channel);

struct DispatchContext {
    ChannelState* channels = nullptr;
    // Песня. Note-Trigger читает из неё keymap инструмента
    // (resolve_sample_index); у сэмпла length_samples, default_volume,
    // global_volume, default_panning, relative_note, finetune; у инструмента
    // четыре огибающие, filter_cutoff и filter_resonance с битом 0x80,
    // velocity_to_cutoff, fadeout_rate, global_volume, instrument_panning,
    // pitch_pan_separation, pitch_pan_center; у песни quirks, frequency_model,
    // filter_follows_note, filter_units_per_octave. Поле, которое начинает
    // читать триггер, заполняет каждый источник Song.
    const soundsinth::model::Song* song = nullptr;
    // SetGlobalVolume/GlobalVolumeSlide и speed в SetPitchOffset. Не nullptr.
    PlayState* ps = nullptr;
    // Параметры общих эффектов (SetEffectParam), по model::FxParam. nullptr -
    // команда без действия.
    uint8_t* fx_params = nullptr;
    // Каналы паттерна, где на этом тике явная установка громкости или
    // панорамы: их голосам короткий доезд (CHN_FASTVOLRAMP у OpenMPT).
    // nullptr - не метить (.mid).
    uint64_t* fast_ramp = nullptr;
    // MOD_PANNING: глубина, на которую сужаются 8xx/E8x MOD. У прочих
    // форматов 100 - панорама как в файле.
    uint8_t mod_pan_percent = 100;

    // NNA: nna_user - указатель вызывающего, не DispatchContext*. Оба поля
    // nullptr - NNA нет.
    void* nna_user                         = nullptr;
    NnaTriggerCallback on_note_trigger_nna = nullptr;
    // Играет ли голос канала - для номера инструмента без ноты у IT
    // (kQuirkItLoneInstrumentEndRetrig); user - nna_user. nullptr - считать,
    // что играет.
    VoicePlayingFn voice_playing = nullptr;
};

// Сброс каналов, панорама и громкость из заголовка - до sequencer_init: он
// разбирает строку 0, и её Xxx, S8x, Mxx и панорама сэмпла ложатся поверх
// заголовка (строка 0 с Mxx, Xxx или S8x - около 8% файлов IT).
// pan_percent - глубина разводки Paula у MOD, проценты, не больше 100: 100 -
// до упора, как у железа, 0 - все каналы по центру. Прочих форматов не
// касается: у них панорама своя, из файла.
void channels_init(const soundsinth::model::Song& song, ChannelState* channels, uint8_t pan_percent = 100);

// Разбор строки: у каждого канала - перехват NoteDelay, сброс флагов
// строки, ячейка (Note-Trigger: сэмпл по keymap, громкость сэмпла; затем
// команды строки). Тонкие слайды - разово здесь, на тике 0; обычные взводят
// *_active.
void dispatch_row_effects(DispatchContext* ctx, const soundsinth::model::PatternCell* cells, uint8_t channel_count);

// Вызывать каждый тик после dispatch_row_effects/sequencer_tick: для
// каналов, у которых ChannelState::delayed_cell_tick совпал с
// tick_in_row, доигрывает отложенную ячейку - сброс строки канала и ячейка,
// как у прохода строки. true - доиграна хоть одна ячейка.
bool dispatch_delayed_notes(DispatchContext* ctx, uint16_t tick_in_row, uint8_t channel_count);

// Вызывать после каждого sequencer_tick()/sequencer_init(): применяет
// потиковые эффекты активных на строке каналов. Слайды и портаменто
// стартуют с тика 1, как в MOD/S3M/XM/IT; Vibrato, Tremolo, Tremor,
// Panbrello, Arpeggio, бенд и огибающие работают и на тике 0.
// frequency_model - шкала period/linear_pitch в этой песне: по ней ветвятся
// портаменто, вибрато, арпеджио и огибающая питча. ps не const:
// GlobalVolumeSlide двигает ps.global_volume здесь же.
// envelope_time_step_q8 - тиков огибающих на тик движка, Q8.8.
// tick_slides - идут ли слайды с тика 1 (высота, громкость, панорама, счётчики
// Retrigger и NoteCut): у файла tick_in_row != 0, у живого MIDI (строка = тик)
// задаёт вызывающий: номер тика нужен отложенным нотам и арпеджио.
void apply_continuous_effects(PlayState& ps, ChannelState* channels, uint8_t channel_count, const soundsinth::model::Song& song, uint32_t envelope_time_step_q8,
                              bool tick_slides);

// Огибающие громкости, панорамы, питча, фильтра и затухание одного канала;
// её же зовут для хвостов NNA. amiga_pitch: тик огибающей питча идёт,
// смещение не применяется. Из quirks - правила: kQuirkFadeoutExponential
// (.mid: затухание - множитель Q16 на тик, огибающая громкости отпущенной
// ноты стоит), kQuirkItEnvelopeSustainLoop (петля удержания IT, конец
// огибающей громкости включает затухание), kQuirkItSilentEnvelopeEndStops
// (голос снимается за нулевой последней точкой). envelope_time_step_q8:
// тиков огибающих на тик, Q8.8 (у .mid default_tempo / текущий темп).
void advance_envelope_and_fadeout(ChannelState& cs, bool amiga_pitch, soundsinth::model::QuirkFlags quirks, uint32_t envelope_time_step_q8);

// Синус IT (ITSinusTable, сверена побайтово с ITTECH.TXT): 256 точек,
// амплитуда +-64 - не 64 точки и +-255, как kVibratoSineTable. Индекс -
// полная фаза 0..255. Общий у вибрато эффекта и автовибрато сэмпла; в
// заголовке - чтобы автовибрато в SRAM не звало функцию во флеше.
inline constexpr int8_t kItSine[256] = {
    0,   2,   3,   5,   6,   8,   9,   11,  12,  14,  16,  17,  19,  20,  22,  23,  // 0-15
    24,  26,  27,  29,  30,  32,  33,  34,  36,  37,  38,  39,  41,  42,  43,  44,  // 16-31
    45,  46,  47,  48,  49,  50,  51,  52,  53,  54,  55,  56,  56,  57,  58,  59,  // 32-47
    59,  60,  60,  61,  61,  62,  62,  62,  63,  63,  63,  64,  64,  64,  64,  64,  // 48-63
    64,  64,  64,  64,  64,  64,  63,  63,  63,  62,  62,  62,  61,  61,  60,  60,  // 64-79
    59,  59,  58,  57,  56,  56,  55,  54,  53,  52,  51,  50,  49,  48,  47,  46,  // 80-95
    45,  44,  43,  42,  41,  39,  38,  37,  36,  34,  33,  32,  30,  29,  27,  26,  // 96-111
    24,  23,  22,  20,  19,  17,  16,  14,  12,  11,  9,   8,   6,   5,   3,   2,   // 112-127
    0,   -2,  -3,  -5,  -6,  -8,  -9,  -11, -12, -14, -16, -17, -19, -20, -22, -23, // 128-143
    -24, -26, -27, -29, -30, -32, -33, -34, -36, -37, -38, -39, -41, -42, -43, -44, // 144-159
    -45, -46, -47, -48, -49, -50, -51, -52, -53, -54, -55, -56, -56, -57, -58, -59, // 160-175
    -59, -60, -60, -61, -61, -62, -62, -62, -63, -63, -63, -64, -64, -64, -64, -64, // 176-191
    -64, -64, -64, -64, -64, -64, -63, -63, -63, -62, -62, -62, -61, -61, -60, -60, // 192-207
    -59, -59, -58, -57, -56, -56, -55, -54, -53, -52, -51, -50, -49, -48, -47, -46, // 208-223
    -45, -44, -43, -42, -41, -39, -38, -37, -36, -34, -33, -32, -30, -29, -27, -26, // 224-239
    -24, -23, -22, -20, -19, -17, -16, -14, -12, -11, -9,  -8,  -6,  -5,  -3,  -2,  // 240-255
};

// Таблица периодов модели Amiga по правилам формата.
soundsinth::model::PeriodTable period_table(soundsinth::model::QuirkFlags quirks);

// Подстройка высоты канала. MOD и XM - finetune (подмена E5x или свой у
// сэмпла), C5 сэмпла. S3M и IT - finetune ноль, S2x подменяет C5 таблицей
// ST3, как у OpenMPT.
int8_t channel_pitch_finetune(soundsinth::model::QuirkFlags quirks, const ChannelState& cs, int8_t sample_finetune);
uint32_t channel_c5(soundsinth::model::QuirkFlags quirks, const ChannelState& cs, uint32_t sample_c5);

// Звучащая высота при glissando (ChannelState::glissando_porta): period
// или linear_pitch канала, прижатые к ноте сетки полутонов. Сетка сдвинута
// на finetune канала (channel_pitch_finetune), у Amiga ещё и на C5
// (channel_c5). nearest == false - первая нота не ниже звучащей высоты,
// true - ближайшая (XM). Во флеше, не в SRAM: горячий цикл TrackerEngine
// зовёт их только на каналах с glissando (около 0.2% проверенных файлов).
// Первая - для модели Amiga, вторая - для Linear.
uint32_t glissando_amiga_period(const ChannelState& cs, soundsinth::model::PeriodTable table, int8_t finetune, uint32_t c5_speed, bool nearest);
int32_t glissando_linear_pitch(const ChannelState& cs, int8_t finetune, bool nearest);

} // namespace soundsinth::engine
