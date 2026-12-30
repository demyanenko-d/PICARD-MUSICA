// SPDX-License-Identifier: MIT
#pragma once

// Конвертер MIDI -> ячейки строки трекера: правила MIDI и состояние каналов.
// Одно ядро у загрузчика .mid (события файла по строкам сетки) и у живого
// входа (события потока по мере прихода): begin_row, handle на каждое
// событие строки, finish_row.
//
// Здесь же сборка инструментов и сэмплов песни из банка.

#include <cstdint>
#include <cstring>

#include "platform/compiler.h"

#include "core/config.h"
#include "core/engine_tick.h"
#include "core/midi/bank_reader.h"
#include "core/model/song.h"
#include "core/midi/midi.h"
#include "core/midi/midi_codes.h"
#include "core/midi/midi_fx.h"
#include "core/midi/midi_sysex.h"
#include "core/midi/preset_pick.h"
#include "core/memory/track_memory.h"
#include "core/codec/pattern_cell_codec.h"

namespace soundsinth::midi {

class LiveMidi;

inline constexpr uint8_t kMaxChannels = SOUNDSINTH_MAX_CHANNELS; // каналов у движка
static_assert(kMaxChannels <= model::kMaxPatternChannels, "the packer row mask is 64 channels");
// Потолок слоёв на ноту - общий с выбором слоёв банка.
inline constexpr uint8_t kMaxLayers = bank::kMaxNoteLayers;
// Бенд канала трекера "не выписан": таких значений бенд не принимает
// (диапазон до 24 полутонов - 1536 единиц 1/64 полутона).
inline constexpr int16_t kBendUnwritten = -32768;
// Выбор RPN пуст (RPN Null, 127/127): Data Entry ничего не меняет.
inline constexpr uint8_t kRpnNone = 127;
// RPN 0/0 - диапазон питч-бенда, 0/1 - точная подстройка, 0/2 - сдвиг по
// полутонам; у подстройки и сдвига центр 64.
inline constexpr uint8_t kRpnMsbTuning      = 0;
inline constexpr uint8_t kRpnPitchBendRange = 0;
inline constexpr uint8_t kRpnFineTune       = 1;
inline constexpr uint8_t kRpnCoarseTune     = 2;
inline constexpr uint8_t kTuningCenter      = 64;
// NRPN 1/32 и 1/33 - срез и резонанс канала, то же, что CC74 и CC71.
inline constexpr uint8_t kNrpnMsbSound  = 1;
inline constexpr uint8_t kNrpnCutoff    = 32;
inline constexpr uint8_t kNrpnResonance = 33;
// Фильтр канала одним словом, как в Effect::SetChannelFilter: срез в битах
// 6:0, подъём резонанса в битах 9:7.
inline constexpr uint8_t kSoundCenter         = 64;
inline constexpr uint16_t kChannelFilterOff   = kSoundCenter;
inline constexpr uint16_t kFilterUnwritten    = 0xffff;
inline constexpr uint32_t kFilterResonanceLsb = 7;
// Чужой срез, при котором нота с задержкой теряет задержку: октава.
inline constexpr int32_t kFilterSnap = 8;
constexpr uint16_t channel_filter(uint8_t cutoff, uint8_t resonance) {
    const uint32_t up = resonance > kSoundCenter ? (resonance - kSoundCenter + 4u) / 9u : 0u; // 0..7
    return static_cast<uint16_t>(cutoff | (up << kFilterResonanceLsb));
}
// Чужой бенд, при котором нота с задержкой теряет задержку: 32 единицы
// 1/64 полутона - 50 центов.
inline constexpr int32_t kBendSnap = 32;

// "Нет" в полях конвертера.
inline constexpr uint8_t kNoNote           = 0xff;   // нота канала трекера, прошлая нота канала MIDI
inline constexpr uint8_t kNoMidiChannel    = 0xff;   // канал трекера ещё ничей
inline constexpr uint8_t kNoPan            = 0xff;   // отложенной панорамы нет
inline constexpr uint8_t kNoTrackerChannel = 0xff;   // в слое клавиши (held) канала нет
inline constexpr uint16_t kNoSongIndex     = 0xffff; // инструмента или записи сэмпла песни нет
// Буферы заполняются memset 0xff: значение "нет" обязано из него получаться.
static_assert(kNoTrackerChannel == 0xff && kNoSongIndex == 0xffff, "held, song_inst_of and bank_to_song_sample are cleared by memset 0xff");

// Шкалы MIDI: данные 0..127, бенд 14 бит с центром 8192; бенд движка - в
// 1/64 полутона.
inline constexpr uint32_t kMidiMax              = 127;
inline constexpr int32_t kBendCenter            = 8192;
inline constexpr int32_t kPitchUnitsPerSemitone = 64;

// Кэш выбора слоёв ноты: строка - пресет, клавиша и полоса силы удара.
inline constexpr uint32_t kLayerCacheBits  = 10;
inline constexpr uint32_t kLayerCacheSlots = 1u << kLayerCacheBits;
struct LayerCacheEntry {
    uint32_t key; // 0 - строка пуста
    uint8_t count;
    bank::NoteLayer items[kMaxLayers];
};

inline constexpr uint16_t kMaxInstruments = codec::kMaxCellInstrument; // 9 бит номера в ячейке

// Ноты, удержанные клавишами: [канал MIDI][нота][слой] -> канал трекера, и
// отпущенные под педалью: [канал MIDI][нота].
inline constexpr uint32_t kHeldBytes    = kChannels * kNotes * kMaxLayers;
inline constexpr uint32_t kPendingBytes = kChannels * kNotes;

// Сетка: строк на долю и тиков на строку.
struct Grid {
    uint8_t rows_per_beat;
    uint8_t ticks_per_row;
};

// Событие канала или служебное (0xf1..0xf6) на тике MIDI.
struct Event {
    uint32_t tick;
    uint8_t status;
    uint8_t d1;
    uint8_t d2;
    uint8_t pad;
};

// Состояние канала MIDI с умолчаниями GM. Доли файлов в комментариях ("архив") - по
// набору из 126 тысяч .mid, числа файлов ("библиотека") - по набору из 726 .mid.
struct MidiChannel {
    ProgramChoice choice;
    uint8_t cc7     = 100;
    uint8_t cc11    = 127;
    uint8_t cc10    = 64;
    uint8_t sustain = 0;
    // Питч-бенд вместе с точной подстройкой, в 1/64 полутона (шкала движка).
    int16_t bend = 0;
    // Точная подстройка RPN 1: шаг старшего байта - ровно 1/64 полутона.
    int8_t tune = 0;
    // Сдвиг клавиш: RPN 2 или параметр партии SysEx.
    int8_t shift = 0;
    // Фильтр канала: CC74 и CC71, центр 64.
    uint8_t cutoff    = kSoundCenter;
    uint8_t resonance = kSoundCenter;
    // Диапазон бенда по RPN0 в полутонах, умолчание GM 2.
    uint8_t bend_range = 2;
    // CC1, колесо модуляции. Явных модуляторов от CC1 в банке нет, работает
    // умолчание SF2 (модулятор 5): CC1 -> vibLfoToPitch, размах 50 центов.
    // Частота LFO банка по freqVibLFO - 5.0 Гц.
    uint8_t cc1 = 0;
    // Давление канала: у SF2 модулятор по умолчанию качает высоту так же, как
    // CC1, размах те же 50 центов. Складывается с CC1 в глубине вибрато.
    uint8_t pressure = 0;
    // CC91 - посыл в общий ревербератор, умолчание 0, а не 40 по GM2: эталон
    // (SpessaSynth) без CC91 реверберации не добавляет. CC91 стоит у 51% архива.
    uint8_t cc91 = 0;
    // CC93 - посыл в общий хорус, умолчание 0, как у CC91.
    uint8_t cc93 = 0;
    // CC94 - посыл в Variation XG или в задержку GS (midi_fx.h).
    uint8_t cc94 = 0;
    // Портаменто: CC65 включает, CC5 задаёт время; задевает 2.25% архива.
    // Трекерный TonePorta делает то же: тянет высоту к ноте ячейки, не
    // перезапуская сэмпл.
    uint8_t porta_on   = 0;
    uint8_t porta_time = 0;
    uint8_t last_note  = kNoNote;
    // Выбор RPN (CC101/CC100) изначально пустой (RPN Null, 127/127): Data Entry
    // (CC6) без выбора ничего не делает. С выбором 0/0 CC6 в начале канала
    // переписывает диапазон бенда - так у 50 файлов библиотеки.
    uint8_t rpn_lsb = kRpnNone;
    uint8_t rpn_msb = kRpnNone;
    // Выбор NRPN: выбор RPN его снимает, и наоборот.
    uint8_t nrpn_msb = kRpnNone;
    uint8_t nrpn_lsb = kRpnNone;

    // Reset All Controllers (CC121, 19% архива), как у OpenMPT, и сверх него
    // CC1 и давление канала 0 по RP-015: CC11 127, бенд в центр, диапазон 2, выбор RPN пустой.
    // CC7, CC10, CC91, портаменто, программа, банк, подстройка и фильтр не сбрасываются; педаль
    // снимает вызывающий - удержанные ноты уходят, как при её отпускании.
    void reset_controllers() {
        cc11       = 127;
        cc1        = 0;
        pressure   = 0;
        bend       = tune;
        bend_range = 2;
        rpn_msb    = kRpnNone;
        rpn_lsb    = kRpnNone;
        nrpn_msb   = kRpnNone;
    }
};

// Канал трекера: что на нём звучит и что в него уже выписано. Каналы
// раздаются динамически и переходят от одного канала MIDI к другому, поэтому
// сверка идёт с последним выписанным, а не с фактом события.
struct TrackerChannel {
    bool pend_off    = false;
    uint8_t midi     = kNoMidiChannel;
    uint8_t note     = kNoNote;
    uint8_t excl     = 0;
    uint8_t vel      = 100;
    uint8_t span     = 32;
    uint8_t pend_pan = kNoPan;
    // Нота, снятая с канала и доигрывающая релиз. Помнится затем, чтобы её
    // повтор лёг на этот же канал: на рояле новый удар по клавише глушит
    // прежнюю струну, а не звучит вместе с ней.
    uint8_t rel_note = kNoNote;
    // Громкость (CC7/CC11) ждёт свободной колонки громкости - как pend_pan.
    bool pend_vol = false;
    int16_t bend  = 0;
    // Скорость вибрато зависит только от частоты тиков - выписывается один раз
    // на канал, дальше только глубина; после смены темпа - заново.
    bool vib_speed_set = false;
    // Последний выписанный фильтр (channel_filter); начало - как у канала движка.
    uint16_t filter = kChannelFilterOff;
    uint16_t inst   = kNoSongIndex; // инструмент канала: скользить можно только к тому же тембру
    // Сколько строк ещё дописывать TonePorta. Команда действует одну строку
    // (tone_porta_active сбрасывается построчно), поэтому скольжение
    // ведётся явно до конца - как Gxx на каждой строке перехода в модуле.
    uint16_t glide = 0;
    uint16_t bs    = bank::kNoSample; // сэмпл банка на канале - условие скольжения
    uint32_t age   = 0;
    // Модульный тик, когда отзвучит релиз снятой ноты: снятие плюс fadeout_ms
    // инструмента (затухание до -48 дБ, после него голос гаснет). 32 бит
    // хватает: тик модуля меньше 4096 x 128 x 255 (паттерны, строки, тики на
    // строку), релиз прибавляет не больше 6686.
    uint32_t quiet_at = 0;
    // Затухание инструмента ноты, мс банка: снятие не ходит по таблицам банка.
    uint16_t rel_ms = 0;
};

// Контроллеры, которые разбирает Converter::on_control. Список один: событие
// не из него до конвертера не доезжает (EventSource::advance), и обработчик
// стал бы мёртвым кодом молча.
constexpr bool controller_handled(uint8_t c) {
    switch (c) {
        case cc::kBankSelect:
        case cc::kModulation:
        case cc::kPortamentoTime:
        case cc::kDataEntry:
        case cc::kVolume:
        case cc::kPan:
        case cc::kExpression:
        case cc::kSustain:
        case cc::kPortamento:
        case cc::kResonance:
        case cc::kBrightness:
        case cc::kReverb:
        case cc::kChorus:
        case cc::kVariation:
        case cc::kNrpnLsb:
        case cc::kNrpnMsb:
        case cc::kRpnLsb:
        case cc::kRpnMsb:
        case cc::kAllSoundOff:
        case cc::kResetAll:
        case cc::kAllNotesOff:
            return true;
        default:
            return false;
    }
}

// Громкость колонки 1..64 по velocity, CC7 и CC11.
uint8_t cell_volume(uint8_t velocity, uint8_t cc7, uint8_t cc11);

// Скорость вибрато CC1 при темпе трекера tempo.
uint8_t vibrato_speed_at(uint32_t tempo);

// Заголовок Song .mid: модель частот, квирки, сведение, фильтр банка, темп
// и скорость сетки.
void init_song_header(model::Song& out, Grid grid, uint32_t tracker_tempo);

// Инструмент банка -> поля Instrument (без огибающих и keymap).
void instrument_from_bank(const bank::BankInstrument& bi, uint32_t ticks_per_second_rounded, model::Instrument& ins);

// Огибающая банка -> огибающая песни; миллисекунды - в тики.
void envelope_from_bank(const bank::BankEnvelope& be, uint32_t ticks_per_second_rounded, model::Envelope& env);

// Запись сэмпла песни из сэмпла банка bs (bs - в file_offset).
void sample_from_bank(const bank::Bank& bank, uint16_t bs, model::SampleDescriptor& d);

// Инструмент песни i из инструмента банка used_instruments[i]; инструменты
// 0..i-1 уже построены - огибающие с ними общие. Сэмпл keymap без номера в
// bank_to_song_sample (kNoSongIndex) - kNoSample. nullptr - готово, иначе причина
// отказа; env_copies растёт на число новых огибающих в арене.
const char* build_instrument(model::Song& out, memory::TrackMemory& mem, const bank::Bank& bank, const uint16_t* used_instruments, uint16_t i,
                             const uint16_t* bank_to_song_sample, uint32_t ticks_per_second_rounded, uint32_t& env_copies);

// Keymap инструмента банка в km (bi.keymap_count мест): сэмпл банка -
// запись песни по bank_to_song_sample, без записи (kNoSongIndex) - kNoSample.
void fill_keymap(const bank::Bank& bank, const bank::BankInstrument& bi, const uint16_t* bank_to_song_sample, model::KeymapRange* km);
// То же и подключить km к инструменту ins.
void attach_keymap(const bank::Bank& bank, const bank::BankInstrument& bi, const uint16_t* bank_to_song_sample, model::KeymapRange* km, model::Instrument& ins);

// Таблица распаковки сэмплов банка - в арене до смены трека, один раз на
// трек: в SRAM постоянно её не держать, трекерным файлам она не нужна.
// nullptr - готово, иначе причина отказа.
const char* ensure_decode_table(const bank::Bank& bank, memory::TrackMemory& mem);

// Инструменты и сэмплы песни из банка, все разом; nullptr - готово, иначе
// причина отказа; env_copies - огибающих в арене.
const char* build_instruments(model::Song& out, memory::TrackMemory& mem, const bank::Bank& bank, const uint16_t* used_instruments,
                              uint16_t used_instrument_count, uint16_t used_sample_count, const uint16_t* bank_to_song_sample,
                              uint32_t ticks_per_second_rounded, uint32_t& env_copies);

// Правила MIDI, состояние каналов и запись в ячейки строки - один объект у
// загрузчика .mid и живого входа. Не на стеке (стек Core1 4 КБ): у
// загрузчика - в PSRAM, у живого входа - в арене.
struct Converter {
    MidiChannel mch[kChannels];
    TrackerChannel tch[kMaxChannels];
    model::PatternCell cells[kMaxChannels];
    // Инструменты песни - по порядку появления; номер даётся в момент
    // постановки ноты, отдельного прохода по событиям нет.
    uint16_t used_instruments[kMaxInstruments];
    // Копия указателей блоба: обращений к банку на ноту десятки.
    bank::Bank bank;
    // Счётчики потерь раскладки: загрузчик - свои LoadStats, живой вход - свои.
    LoadStats* stats = nullptr;
    Grid grid;
    bool drum_channel[kChannels];
    ResetKind mode                 = ResetKind::None; // последний сброс
    uint8_t* held                  = nullptr;         // kHeldBytes: [канал MIDI][нота][слой] -> канал трекера
    uint8_t* pending               = nullptr;         // kPendingBytes: клавиша отпущена, держит педаль
    LayerCacheEntry* layer_cache   = nullptr;
    uint16_t* song_inst_of         = nullptr;
    uint16_t* bank_to_song_sample  = nullptr;
    uint16_t used_instrument_count = 0;
    uint16_t used_sample_count     = 0;
    uint32_t age                   = 0;
    uint32_t mt                    = 0; // тик модуля разбираемого события
    uint8_t cur_tempo              = 0;
    uint8_t vibrato_speed          = 0;
    // Общая громкость, запрошенная SysEx: выписывает её проход строки.
    uint8_t want_global    = 0;
    uint8_t global_default = 128; // общая громкость песни - для сброса GM/GS/XG
    // Параметры общих эффектов: запрошенные SysEx и последние выписанные в
    // ячейки. Выписывает finish_row при расхождении.
    uint8_t want_fx[static_cast<uint32_t>(model::FxParam::Count)] = {model::kFxParamDefault, model::kFxParamDefault, model::kFxParamDefault};
    uint8_t cur_fx[static_cast<uint32_t>(model::FxParam::Count)]  = {model::kFxParamDefault, model::kFxParamDefault, model::kFxParamDefault};
    uint8_t used                                                  = 0; // что выписано в ячейки, model::MidiUse
    // Блоки эффектов XG и GS и посылы каналов с их учётом: пересчёт - на
    // строке, где что-то сменилось.
    EffectBlocks fx_blocks;
    FxSends fx_sends[kChannels];
    bool fx_dirty = true;
    model::ChannelSends sends[kMaxChannels]; // Song::channel_sends
    // Параметры эха: у файла - по первой строке с посылом, у живого входа -
    // нынешние.
    model::DelayConfig delay;
    uint8_t delay_block = 0;
    // Живой вход: номера инструментов и записи сэмплов выдаёт он, о
    // взятом сэмпле узнаёт (подгрузить PCM, отметить звучание). nullptr -
    // загрузчик файла: потолок инструментов - номер в ячейке, сэмплов нет.
    LiveMidi* live = nullptr;

    // Заново с начала трека, сохранив нумерацию. Номера инструментов и
    // записей сэмплов песни раздаются по ходу разбора и уже запечены в неё -
    // сбросить их значило бы получить другую песню. Сбрасывается только то,
    // что ведёт игру: состояние каналов MIDI и трекера, ячейки строки,
    // держащиеся ноты и педаль.
    //
    void reset_for_replay(uint8_t start_tempo, uint8_t global_volume);
    // Служебные карты - пустыми: инструментов и сэмплов песни нет, нот не
    // держится, кэш слоёв пуст. Указатели уже стоят.
    void clear_maps(uint16_t bank_instruments, uint16_t bank_samples);

    // --- Запись в ячейки строки ---

    // Панорама - в колонку громкости (там шкала сразу 0..64, без огрубления
    // /4 колонки эффекта), колонка эффекта остаётся таймингу и бенду. На строке
    // с нотой колонка громкости занята velocity - тогда откладываем.
    SOUNDSINTH_NOINLINE void put_pan(uint32_t c, uint8_t pan);
    // Панорама канала: зона банка плюс CC10 канала MIDI, 0..64.
    uint8_t channel_pan(uint32_t c, uint8_t cc10) const {
        const int32_t pv = static_cast<int32_t>(tch[c].span) + (static_cast<int32_t>(cc10) - 64) / 2;
        return static_cast<uint8_t>(pv < 0 ? 0 : (pv > 64 ? 64 : pv));
    }
    // Громкость звучащего канала по CC7/CC11 его канала MIDI. Громкость
    // канала и экспрессия меняются по ходу ноты - на этом держатся наплывы и
    // приглушения партий. Колонка громкости бывает занята (velocity ноты этой
    // строки, панорама) - тогда громкость откладывается на следующую строку,
    // иначе звучащая нота осталась бы на старой громкости до следующей ноты.
    SOUNDSINTH_NOINLINE void refresh_volume(uint32_t c);
    // Бенд абсолютный: пропустить нельзя, только отложить, но откладывать
    // некуда - колонка эффекта одна. Кладём, если свободна; иначе значение
    // доедет следующим изменением или строкой через сверку tch[c].bend.
    SOUNDSINTH_NOINLINE void put_bend(uint32_t c, int32_t units);
    // Фильтр канала MIDI - в свободную колонку эффекта или вместе с нулевым
    // бендом; занята - следующей строкой, сверкой tch[c].filter.
    SOUNDSINTH_NOINLINE void put_filter(uint32_t c, uint16_t filter);
    uint16_t filter_of(uint8_t ch) const { return channel_filter(mch[ch].cutoff, mch[ch].resonance); }
    // Фильтр канала трекера чужой для канала MIDI ch: другой резонанс или срез
    // дальше kFilterSnap. Ход CC74 своего канала меньше.
    bool stale_filter(uint32_t c, uint8_t ch) const {
        const uint16_t want = filter_of(ch);
        const int32_t cut   = static_cast<int32_t>(tch[c].filter & kDataMask) - static_cast<int32_t>(want & kDataMask);
        return tch[c].filter >> kFilterResonanceLsb != want >> kFilterResonanceLsb || cut > kFilterSnap || cut < -kFilterSnap;
    }
    // Очередь колонки эффекта: тайминг ноты (TonePorta и NoteDelay на note-on)
    // вытесняет всё, прочие писатели кладут только в пустую. Вытесненный бенд
    // помечается невыписанным - догон повторит его следующей строкой, иначе
    // сверка tch[c].bend считала бы его выписанным до следующего изменения.
    SOUNDSINTH_NOINLINE void put_note_effect(uint32_t c, model::Effect type, uint8_t param);

    // --- Снятие ноты ---

    // Снятие ноты: общий путь для note-off и отпускания педали.
    // Снятие одного канала: kNoteOff в свободную колонку ноты, иначе на
    // следующей строке; канал больше не звучащий.
    // hard - глушить сразу (CC120 All Sound Off): в колонку ноты kNoteCut,
    // а не kNoteOff с релизом, как у SF2-синтезаторов.
    SOUNDSINTH_NOINLINE void release_channel(uint8_t c, uint8_t at_delay, bool hard = false);
    SOUNDSINTH_NOINLINE void release_note(uint8_t midi_ch, uint8_t note, uint8_t at_delay, bool hard = false);
    // Забыть канал за его клавишей: канал забрала другая нота (кража
    // самого давнего, обрыв по классу). Иначе снятие прежней клавиши
    // писало бы kNoteOff в канал уже новой ноты.
    SOUNDSINTH_NOINLINE void forget_channel(uint32_t c);

    // --- Строка и события ---

    // Начало строки: то, что не влезло в прошлую.
    void begin_row();

    // Слои ноты: пресет банка, кэш выбора и признание слоя - номер
    // инструмента, запись сэмпла, заказ PCM. Идемпотентно: живой вход зовёт
    // это заранее, по упреждению, а потом ещё раз на самой ноте.
    uint32_t acquire_layers(uint8_t bank_no, uint8_t program, uint8_t note, uint8_t velocity, bank::NoteLayer (&picked)[kMaxLayers], bool& capped);
    // Номер песни инструменту банка bi и запись песни сэмплу банка bs, если
    // их ещё нет. false - не дали (слой отпадает), capped.
    bool assign_song_instrument(uint16_t bi, bool& capped);
    bool assign_song_sample(uint16_t bs, bool& capped);

    // Слои клавиши note канала MIDI ch в held и её пометка педали в pending.
    uint8_t* held_slot(uint32_t ch, uint32_t note) { return held + (ch * kNotes + note) * kMaxLayers; }
    uint8_t& pending_at(uint32_t ch, uint32_t note) { return pending[ch * kNotes + note]; }

    // Событие на тике модуля at_mt; delay - его тики от начала строки.
    void handle(const Event& e, uint32_t at_mt, uint8_t delay);
    // Канал играет ударные: объявлен ударным или сам выбрал их банком.
    bool plays_drums(uint8_t ch) const { return drum_channel[ch] || bank_is_drums(mch[ch].choice, mode); }
    // Клавиша со сдвигом канала; за краем клавиатуры - ближайшая октава.
    uint8_t shifted_key(uint8_t ch, uint8_t note) const;
    void release_keys(uint8_t ch, uint8_t delay);
    void drums_changed(uint8_t ch, bool was, uint8_t delay);
    SOUNDSINTH_NOINLINE void set_bend(uint8_t ch, int32_t units);
    SOUNDSINTH_NOINLINE void set_key_shift(uint8_t ch, uint8_t value, uint8_t delay);
    SOUNDSINTH_NOINLINE void on_pitch_bend(uint8_t ch, uint8_t lsb, uint8_t msb);
    SOUNDSINTH_NOINLINE void on_control(uint8_t ch, uint8_t cc, uint8_t value, uint8_t delay);
    SOUNDSINTH_NOINLINE void on_note_on(uint8_t ch, uint8_t note, uint8_t velocity, uint8_t delay);

    // --- Части note-on ---

    // Вариация или эффект XG, который в банке есть, - в used.
    SOUNDSINTH_NOINLINE void mark_preset(const PresetRef& preset, uint8_t asked_bank);
    // Портаменто: канал, где прежняя нота канала MIDI ещё звучит тем же
    // инструментом и сэмплом, - новая нота тянет высоту на нём. kMaxChannels -
    // такого нет.
    SOUNDSINTH_NOINLINE uint32_t find_glide_channel(uint8_t ch, uint8_t note, uint16_t inst, uint16_t bs_idx) const;
    // Канал под новую ноту; счётчики note_restacks и steals.
    SOUNDSINTH_NOINLINE uint32_t pick_channel(uint8_t ch, uint8_t note, bool delayed);
    // Оборвать ноты канала MIDI с тем же exclusiveClass, кроме pick.
    SOUNDSINTH_NOINLINE void cut_exclusive_class(uint8_t ch, uint8_t excl, uint32_t pick, uint8_t delay);
    // TonePorta на канале pick и сколько строк его повторять.
    SOUNDSINTH_NOINLINE void start_glide(uint32_t pick, uint8_t ch, uint8_t note);
    // Прежние каналы клавиши, не взятые заново, - в слот; не влезли -
    // снять. Остаток слота пустой.
    SOUNDSINTH_NOINLINE void keep_previous_channels(uint8_t* slot, const uint8_t* prev_slot, uint32_t used, uint8_t ch, uint8_t note, uint8_t delay);

    // Снять ноты канала MIDI, удержанные педалью.
    void release_sustained(uint8_t ch, uint8_t delay) {
        for (uint32_t n = 0; n < kNotes; ++n) {
            if (pending_at(ch, n)) release_note(ch, static_cast<uint8_t>(n), delay);
        }
    }
    // Канал трекера звучит от канала MIDI ch: клавиша нажата или идёт релиз.
    // Контроллеры канала MIDI, как у SF2 (SpessaSynth computeModulatorsAll),
    // действуют на все его голоса, и в релизе тоже.
    bool sounding_from(uint32_t c, uint8_t ch) const { return tch[c].midi == ch && (tch[c].note != kNoNote || tch[c].quiet_at > mt); }
    // Громкость звучащих каналов канала MIDI - по его CC7/CC11.
    void refresh_channel_volumes(uint8_t ch) {
        for (uint32_t c = 0; c < kMaxChannels; ++c) {
            if (sounding_from(c, ch)) refresh_volume(c);
        }
    }
    // Панорама из колонки эффекта уезжает в отложенную: шкала эффекта
    // 0..255, колонки громкости 0..64.
    void defer_effect_pan(uint32_t c) { tch[c].pend_pan = static_cast<uint8_t>(cells[c].effect.param >> 2); }
    // Параметр FineVibrato: скорость в старшем нибле, глубина без сдвига -
    // тот же размах, что у колонки громкости, даёт нибл depth * 4.
    uint8_t fine_vibrato_param(uint8_t depth) const { return static_cast<uint8_t>((vibrato_speed << 4) | (depth * 4)); }

    // Конец строки: параметры общих эффектов, затем по каналам посыл
    // реверберации, скольжение, бенд, посыл хоруса, вибрато.
    void finish_row(uint64_t row_mt);
    SOUNDSINTH_NOINLINE void refresh_sends();
    uint32_t beat_time() const;
    void put_sends(uint32_t c, const FxSends& s);

    // Первая свободная колонка эффекта строки - темпу, общей громкости и
    // параметрам общих эффектов (номер параметра в rate). false - все
    // заняты, писателю ждать следующей строки.
    bool write_row_effect(model::Effect type, uint8_t param, model::SlideRate rate = model::SlideRate::PerTick) {
        for (uint32_t c = 0; c < kMaxChannels; ++c) {
            if (cells[c].effect.type != model::Effect::None) continue;
            cells[c].effect.type  = type;
            cells[c].effect.rate  = rate;
            cells[c].effect.param = param;
            return true;
        }
        return false;
    }

    // Новый темп. Частота вибрато - тиков в секунду * speed / 64: с новым
    // темпом скорость выписывается заново, иначе вместо 5 Гц было бы
    // 5 * новый / старый.
    void set_tempo(uint8_t tempo) {
        cur_tempo        = tempo;
        const uint8_t vs = vibrato_speed_at(cur_tempo);
        if (vs == vibrato_speed) return;
        vibrato_speed = vs;
        for (uint32_t c = 0; c < kMaxChannels; ++c) {
            tch[c].vib_speed_set = false;
        }
    }
};

} // namespace soundsinth::midi
