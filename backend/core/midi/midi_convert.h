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
#include "core/midi/bank_reader.h"
#include "core/model/song.h"
#include "core/midi/midi.h"
#include "core/midi/midi_codes.h"
#include "core/memory/track_memory.h"
#include "core/codec/pattern_cell_codec.h"

namespace soundsinth::midi {

using soundsinth::model::Effect;
using soundsinth::model::Envelope;
using soundsinth::model::FxParam;
using soundsinth::model::Instrument;
using soundsinth::model::KeymapRange;
using soundsinth::model::kFxParamDefault;
using soundsinth::model::kNoteNone;
using soundsinth::model::kNoteOff;
using soundsinth::model::PatternCell;
using soundsinth::model::SampleDescriptor;
using soundsinth::model::SlideRate;
using soundsinth::model::Song;
using soundsinth::model::VolumeColumnType;

constexpr uint8_t kMaxChannels = SOUNDSINTH_MAX_CHANNELS; // каналов у движка
static_assert(kMaxChannels <= soundsinth::model::kMaxPatternChannels, "the packer row mask is 64 channels");
// Потолок слоёв на ноту - общий с выбором слоёв банка.
constexpr uint8_t kMaxLayers = bank::kMaxNoteLayers;
// Бенд канала трекера "не выписан": таких значений бенд не принимает
// (диапазон до 24 полутонов - 1536 единиц 1/64 полутона).
constexpr int16_t kBendUnwritten = -32768;
// Выбор RPN пуст (RPN Null, 127/127): Data Entry ничего не меняет.
constexpr uint8_t kRpnNone = 127;
// RPN 0/0 - диапазон питч-бенда.
constexpr uint8_t kRpnPitchBendRange = 0;
// Общая громкость из SysEx едет в таймлайн своим событием: у неё своё время,
// а канала нет. Значения 0xf1..0xf6 в дорожке SMF не встречаются.
constexpr uint8_t kMasterVolumeStatus = 0xf1;
// Объявление канала ударным из SysEx - тоже своим событием: у живого потока
// оно приходит по ходу игры, а не известно заранее, как у файла. d1 - канал,
// d2 - ударный он теперь или нет.
constexpr uint8_t kDrumChannelStatus = 0xf2;
// Параметр общего эффекта из SysEx (sysex_effect_param): d1 - номер
// FxParam, d2 - значение 0..127.
constexpr uint8_t kEffectParamStatus = 0xf3;

// Кэш выбора слоёв ноты: строка - пресет, клавиша и полоса силы удара.
constexpr uint32_t kLayerCacheSlots = 1024;
struct LayerCacheEntry {
    uint32_t key; // 0 - строка пуста
    uint8_t count;
    bank::NoteLayer items[kMaxLayers];
};

constexpr uint16_t kMaxInstruments = codec::kMaxCellInstrument; // 9 бит номера в ячейке

// Сетка: строк на долю и тиков на строку.
struct Grid {
    uint8_t rows_per_beat;
    uint8_t ticks_per_row;
};

// Событие канала или служебное (0xf1..0xf3) на тике MIDI.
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
    uint8_t program = 0, bank_msb = 0;
    uint8_t cc7 = 100, cc11 = 127, cc10 = 64;
    uint8_t sustain = 0;
    // Питч-бенд в 1/64 полутона (шкала движка).
    int16_t bend = 0;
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
    // Портаменто: CC65 включает, CC5 задаёт время; задевает 2.25% архива.
    // Трекерный TonePorta делает то же: тянет высоту к ноте ячейки, не
    // перезапуская сэмпл.
    uint8_t porta_on = 0, porta_time = 0, last_note = 0xff;
    // Выбор RPN (CC101/CC100) изначально пустой (RPN Null, 127/127): Data Entry
    // (CC6) без выбора ничего не делает. С выбором 0/0 CC6 в начале канала
    // переписывает диапазон бенда - так у 50 файлов библиотеки.
    uint8_t rpn_lsb = kRpnNone, rpn_msb = kRpnNone;

    // Reset All Controllers (CC121, 19% архива), как у OpenMPT, и сверх него
    // CC1 и давление канала 0 по RP-015: CC11 127, бенд в центр, диапазон 2, выбор RPN пустой.
    // CC7, CC10, CC91, портаменто, программа и банк не сбрасываются; педаль
    // снимает вызывающий - удержанные ноты уходят, как при её отпускании.
    void reset_controllers() {
        cc11       = 127;
        cc1        = 0;
        pressure   = 0;
        bend       = 0;
        bend_range = 2;
        rpn_msb    = kRpnNone;
        rpn_lsb    = kRpnNone;
    }
};

// Канал трекера: что на нём звучит и что в него уже выписано. Каналы
// раздаются динамически и переходят от одного канала MIDI к другому, поэтому
// сверка идёт с последним выписанным, а не с фактом события.
struct TrackerChannel {
    bool pend_off = false;
    uint8_t midi = 0xff, note = 0xff, excl = 0, vel = 100, span = 32, pend_pan = 0xff;
    // Нота, снятая с канала и доигрывающая релиз. Помнится затем, чтобы её
    // повтор лёг на этот же канал: на рояле новый удар по клавише глушит
    // прежнюю струну, а не звучит вместе с ней.
    uint8_t rel_note = 0xff;
    // Громкость (CC7/CC11) ждёт свободной колонки громкости - как pend_pan.
    bool pend_vol = false;
    int16_t bend  = 0;
    // Скорость вибрато зависит только от частоты тиков - выписывается один раз
    // на канал, дальше только глубина; после смены темпа - заново.
    bool vib_speed_set = false;
    uint8_t rev        = 0xff;
    // Последний выписанный посыл хоруса. Начало 0, как у канала движка:
    // файл без CC93 не получает ни одной команды хоруса.
    uint8_t cho   = 0;
    uint16_t inst = 0xffff; // инструмент канала: скользить можно только к тому же тембру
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

// Громкость колонки 1..64 по velocity, CC7 и CC11.
uint8_t cell_volume(uint8_t velocity, uint8_t cc7, uint8_t cc11);

// Тиков в секунду у движка - 2 * tempo / 5, с отбрасыванием: скорость
// вибрато и скольжения. Темп не ниже kMinTempo (32), тиков не меньше 12.
inline uint32_t engine_ticks_per_second(uint32_t tempo) {
    return 2u * tempo / 5u;
}

// Миллисекунды в тики движка точной дробью, без округления частоты тиков.
// В 32 битах: ms из uint16 банка, темп до 255 - произведение меньше 2^25.
inline uint32_t ms_to_engine_ticks(uint32_t ms, uint32_t tempo) {
    return ms * 2u * tempo / 5000u;
}

// Скорость вибрато CC1 при темпе трекера tempo.
uint8_t vibrato_speed_at(uint32_t tempo);

// Заголовок Song .mid: модель частот, квирки, сведение, фильтр банка, темп
// и скорость сетки.
void init_song_header(Song& out, Grid grid, uint32_t tracker_tempo);

// Инструмент банка -> поля Instrument (без огибающих и keymap).
void instrument_from_bank(const bank::BankInstrument& bi, uint32_t ticks_per_second_rounded, Instrument& ins);

// Огибающая банка -> огибающая песни; миллисекунды - в тики.
void envelope_from_bank(const bank::BankEnvelope& be, uint32_t ticks_per_second_rounded, Envelope& env);

// Запись сэмпла песни из сэмпла банка bs (bs - в file_offset).
void sample_from_bank(const bank::Bank& bank, uint16_t bs, SampleDescriptor& d);

// Инструмент песни i из инструмента банка used_instruments[i]; инструменты
// 0..i-1 уже построены - огибающие с ними общие. Сэмпл keymap без номера в
// bank_to_song_sample (0xffff) - kNoSample. nullptr - готово, иначе причина
// отказа; env_copies растёт на число новых огибающих в арене.
const char* build_instrument(Song& out, memory::TrackMemory& mem, const bank::Bank& bank, const uint16_t* used_instruments, uint16_t i,
                             const uint16_t* bank_to_song_sample, uint32_t ticks_per_second_rounded, uint32_t& env_copies);

// Keymap инструмента банка в km (bi.keymap_count мест): сэмпл банка -
// запись песни по bank_to_song_sample, без записи (0xffff) - kNoSample.
void fill_keymap(const bank::Bank& bank, const bank::BankInstrument& bi, const uint16_t* bank_to_song_sample, KeymapRange* km);

// Инструменты и сэмплы песни из банка, все разом; nullptr - готово, иначе
// причина отказа; env_copies - огибающих в арене.
const char* build_instruments(Song& out, memory::TrackMemory& mem, const bank::Bank& bank, const uint16_t* used_instruments, uint16_t used_instrument_count,
                              uint16_t used_sample_count, const uint16_t* bank_to_song_sample, uint32_t ticks_per_second_rounded, uint32_t& env_copies);

// Правила MIDI, состояние каналов и запись в ячейки строки - один объект у
// загрузчика .mid и живого входа. Не на стеке (стек Core1 4 КБ): у
// загрузчика - в PSRAM, у живого входа - в арене.
struct Converter {
    MidiChannel mch[kChannels];
    TrackerChannel tch[kMaxChannels];
    PatternCell cells[kMaxChannels];
    // Инструменты песни - по порядку появления; номер даётся в момент
    // постановки ноты, отдельного прохода по событиям нет.
    uint16_t used_instruments[kMaxInstruments];
    // Копия указателей блоба: обращений к банку на ноту десятки.
    bank::Bank bank;
    // Счётчики потерь раскладки: загрузчик - свои LoadStats, живой вход - свои.
    LoadStats* stats = nullptr;
    Grid grid;
    bool drum_channel[kChannels];
    uint8_t* held                  = nullptr; // [канал MIDI][нота][слой] -> канал трекера
    uint8_t* pending               = nullptr; // клавиша отпущена, держит педаль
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
    uint8_t want_global = 0;
    // Параметры общих эффектов: запрошенные SysEx и последние выписанные в
    // ячейки. Выписывает finish_row при расхождении.
    uint8_t want_fx[static_cast<uint32_t>(FxParam::Count)] = {kFxParamDefault, kFxParamDefault, kFxParamDefault};
    uint8_t cur_fx[static_cast<uint32_t>(FxParam::Count)]  = {kFxParamDefault, kFxParamDefault, kFxParamDefault};
    bool reverb_used                                       = false;
    bool chorus_used                                       = false;
    // Живой вход: потолки песни и колбэки. У загрузчика файла потолок
    // инструментов - номер в ячейке, сэмплов - без потолка, колбэков нет.
    // alloc_instrument - номер новому инструменту (0xffff - нет, нота без
    // этого слоя); on_new_instrument - номер дан, строить сразу (false - не
    // построился, слой отпадает); on_sample - нота взяла сэмпл банка
    // инструментом песни song_inst (подгрузить PCM, отметить звучание).
    uint16_t max_instruments                 = kMaxInstruments;
    uint16_t max_samples                     = 0xffff;
    uint16_t (*alloc_instrument)(void* user) = nullptr;
    // Запись песни сэмплу банка без записи (0xffff - нет, слой отпадает).
    uint16_t (*alloc_sample)(void* user, uint16_t bank_sample)              = nullptr;
    bool (*on_new_instrument)(void* user, uint16_t song_inst)               = nullptr;
    void (*on_sample)(void* user, uint16_t song_inst, uint16_t bank_sample) = nullptr;
    void* hook_user                                                         = nullptr;

    // Заново с начала трека, сохранив нумерацию. Номера инструментов и
    // записей сэмплов песни раздаются по ходу разбора и уже запечены в неё -
    // сбросить их значило бы получить другую песню. Сбрасывается только то,
    // что ведёт игру: состояние каналов MIDI и трекера, ячейки строки,
    // держащиеся ноты и педаль.
    //
    // held/pending - чужие буферы, их размеры знает вызывающий.
    void reset_for_replay(uint32_t held_bytes, uint32_t pending_bytes, uint8_t start_tempo, uint8_t global_volume);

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
    // Очередь колонки эффекта: тайминг ноты (TonePorta и NoteDelay на note-on)
    // вытесняет всё, прочие писатели кладут только в пустую. Вытесненный бенд
    // помечается невыписанным - догон повторит его следующей строкой, иначе
    // сверка tch[c].bend считала бы его выписанным до следующего изменения.
    SOUNDSINTH_NOINLINE void put_note_effect(uint32_t c, Effect type, uint8_t param);

    // --- Снятие ноты ---

    // Снятие ноты: общий путь для note-off и отпускания педали.
    // Снятие одного канала: kNoteOff в свободную колонку ноты, иначе на
    // следующей строке; канал больше не звучащий.
    // hard - глушить сразу (CC120 All Sound Off): в колонку ноты kNoteCut,
    // а не kNoteOff с релизом, как у SF2-синтезаторов.
    SOUNDSINTH_NOINLINE void release_channel(uint8_t c, uint8_t at_delay, bool hard = false);
    SOUNDSINTH_NOINLINE void release_note(uint8_t mch, uint8_t note, uint8_t at_delay, bool hard = false);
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
    uint32_t select_layers(uint8_t bank_no, uint8_t program, uint8_t note, uint8_t velocity, bank::NoteLayer (&picked)[bank::kMaxNoteLayers], bool& capped);

    // Событие на тике модуля at_mt; delay - его тики от начала строки.
    void handle(const Event& e, uint32_t at_mt, uint8_t delay);

    // Конец строки: параметры общих эффектов, затем по каналам посыл
    // реверберации, скольжение, бенд, посыл хоруса, вибрато.
    void finish_row(uint64_t row_mt);

    // Первая свободная колонка эффекта строки - темпу и общей громкости.
    // false - все заняты, писателю ждать следующей строки.
    bool write_row_effect(Effect type, uint8_t param) {
        for (uint32_t c = 0; c < kMaxChannels; ++c) {
            if (cells[c].effect.type != Effect::None) continue;
            cells[c].effect.type  = type;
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
