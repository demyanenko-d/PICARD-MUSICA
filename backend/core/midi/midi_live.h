// SPDX-License-Identifier: MIT
#pragma once

// Живой вход MIDI: события потока -> строки ячеек тем же конвертером, что у
// загрузчика .mid. Песня без паттернов: инструменты и
// записи сэмплов банка добавляются в неё при первой ноте программы, PCM
// подгружается по запросу (RequestFn).
//
// Инструмент строится сразу при первой ноте. Запись сэмпла песни - по
// первой ноте в его зоне: keymap живых инструментов дописывается её
// номером. Номеров инструментов kLiveMaxInstruments: когда они или память
// кончаются, номер отдаётся дольше всех не звучавшему инструменту. Записи,
// на которые не ссылается ни один живой keymap, отдаются заранее, с
// подтверждением от загрузчика: PCM записи держит другое ядро.
//
// Память инструментов. Огибающие - места постоянного размера, место не
// двигается: канал движка держит указатель на огибающую звучащей ноты.
// Инструменты с общей огибающей банка делят одно место. Keymap - общий пул:
// кончился - все живые keymap переписываются из банка подряд. Keymap
// читается только при выборе сэмпла под ноту, поэтому переписывать можно
// между строками на ядре рендера.

#include <cstdint>

#include "core/midi/bank_reader.h"
#include "core/model/song.h"
#include "core/midi/midi.h"
#include "core/midi/midi_convert.h"
#include "core/memory/track_memory.h"

namespace soundsinth::midi {

// Потолки живой песни. Инструменты, записи сэмплов и пул keymap - в PSRAM,
// огибающие и таблицы записей - в резидентной арене.
inline constexpr uint16_t kLiveMaxInstruments = 128;
inline constexpr uint16_t kLiveMaxSamples     = 384;
inline constexpr uint16_t kLiveEnvelopes      = 112;
// Столько записей держать свободными или уходящими: отдача идёт заранее,
// нота не ждёт подтверждения с другого ядра.
inline constexpr uint16_t kLiveRecordReserve = 32;
// Диапазонов в пуле keymap: 128 самых длинных keymap банка Timbres of Heaven
// - 12046 (замер 2026-12-20), у GeneralUser GS - 7471.
inline constexpr uint32_t kLiveKeymapRanges = 12288;
// Сколько строк запись считается свежей; строка - тик, 10 мс, фора ноты -
// 10 строк. Отдать свежую запись - рискнуть нотой, которая на неё уже едет.
inline constexpr uint32_t kRecentRows = 20;

class LiveMidi {
public:
    // Нота взяла запись сэмпла песни song_sample: подгрузить PCM. Зовётся на
    // каждой ноте, повтор отсекает очередь загрузчика.
    using RequestFn = void (*)(void* user, uint16_t song_sample);
    // Запись song_sample уходит: выбросить её PCM, когда голоса его не
    // держат, и подтвердить record_retired. До подтверждения номер не
    // выдаётся: PCM записи - у загрузчика на другом ядре.
    using RetireFn = void (*)(void* user, uint16_t song_sample);

    // Песня заново поверх памяти трека: вызывающий уже сбросил память трека.
    // ticks_per_row и tempo - сетка и темп живого режима. nullptr - готово, иначе причина отказа.
    const char* begin(model::Song& song, memory::TrackMemory& mem, const bank::Bank& bank, uint8_t ticks_per_row, uint8_t tempo, RequestFn request,
                      RetireFn retire, void* user);

    // PCM записи выброшен, номер свободен.
    void record_retired(uint16_t song_sample);

    // Подгрузке не хватило PSRAM: отдать давнюю запись без ссылок, а нет
    // такой - снять молчащий инструмент и отдать запись после него. Страницы
    // освобождает подгрузка, когда голоса отпустят PCM.
    void free_pcm();

    // Канал ударный (GS/XG SysEx назначения); после begin - десятый.
    void set_drum_channel(uint8_t channel, bool drums) {
        if (channel < kChannels) cv_->drum_channel[channel] = drums;
    }
    bool drum_channel(uint8_t channel) const { return channel < kChannels && cv_->drum_channel[channel]; }

    // Поток прислал ненулевой посыл на ревербератор (CC91). Линии заведены
    // всегда, но шина молчит, пока этого не случилось.
    bool reverb_used() const { return (cv_->used & model::kMidiReverb) != 0; }

    // Линия эха, 128 КБ PSRAM: берётся со свободных страниц, когда поток
    // прислал посыл эха, и уходит со сменой трека. Место - у подгрузки
    // сэмплов: страницы раздаёт она. Не нашлось - повтор через секунду.
    bool wants_delay_line() const {
        return (cv_->used & model::kMidiDelay) != 0 && song_->delay_line == nullptr && static_cast<int32_t>(row_ - delay_retry_row_) >= 0;
    }
    SOUNDSINTH_NOINLINE void take_delay_line(memory::TrackMemory& mem);

    // Упреждение: нота ещё не звучит, но её инструмент уже построен, записи
    // сэмплов выданы и PCM заказан - к своему тику сэмпл успеет доехать.
    // Идемпотентно: та же нота на своём тике пройдёт этот путь ещё раз.
    // choice, drum и mode - какими они будут к моменту ноты, их ведёт
    // вызывающий: программа могла смениться событием, которое ещё ждёт
    // своего тика.
    void prefetch_note(const ProgramChoice& choice, bool drum, ResetKind mode, uint8_t ch, uint8_t note, uint8_t velocity);

    // Строка: begin_row, события строки, finish_row; ячейки - row() до
    // следующего begin_row.
    void begin_row();
    // Событие канала; delay - тиков от начала строки, меньше ticks_per_row.
    void event(uint8_t status, uint8_t d1, uint8_t d2, uint8_t delay);
    void finish_row();
    const model::PatternCell* row() const { return cv_->cells; }

    // Инструмент банка за номером песни (для проверок).
    uint16_t bank_instrument(uint16_t song_inst) const { return cv_->used_instruments[song_inst]; }

    // Потери раскладки (кражи каналов, ноты сверх потолков); инструменты, не
    // вставшие и после вытеснения; слои без свободной записи сэмпла;
    // вытеснено инструментов; отдано записей.
    const LoadStats& stats() const { return stats_; }
    uint32_t instruments_failed() const { return counters_.instruments_failed; }
    uint32_t samples_capped() const { return counters_.samples_capped; }
    uint32_t instruments_evicted() const { return counters_.instruments_evicted; }
    uint32_t records_retired() const { return counters_.records_retired; }

    // Построено инструментов и заведено записей.
    uint32_t instruments_built() const { return counters_.instruments_built; }
    uint32_t records_allocated() const { return counters_.records_allocated; }

    // Причины молчащей ноты (no_sample у движка), по счётчику на каждую.
    // Заведено не в упреждении, а на тике самой ноты: заказать PCM уже
    // поздно, подгрузка живёт на другой задаче.
    uint32_t instruments_late() const { return counters_.instruments_late; }
    uint32_t records_late() const { return counters_.records_late; }
    // Запись отдана, хотя к ней обращались меньше kRecentRows строк назад:
    // её PCM выбросили, а нота на неё могла уже ехать в очереди.
    uint32_t records_retired_recent() const { return counters_.records_retired_recent; }
    // Работа в тике рендера, растущая с числом живых инструментов, в
    // просмотренных элементах: ссылки keymap при заведении записи и поиск
    // давних записей.
    uint32_t keymap_visits() const { return counters_.keymap_visits; }
    uint32_t retire_calls() const { return counters_.retire_calls; }
    uint32_t retire_keymap_visits() const { return counters_.retire_keymap_visits; }
    uint32_t retire_record_visits() const { return counters_.retire_record_visits; }

private:
    // Части begin: массивы песни, огибающие, записи и пул keymap в арене;
    // служебные карты конвертера в зоне паттернов PSRAM; поля конвертера.
    // nullptr - готово, иначе причина отказа.
    const char* alloc_resident(model::Song& song, memory::TrackMemory& mem, const bank::Bank& bank);
    const char* alloc_maps(memory::TrackMemory& mem, const bank::Bank& bank);
    void setup_converter(const bank::Bank& bank, uint8_t ticks_per_row, uint8_t tempo, uint8_t global_volume);

    uint32_t delay_retry_row_ = 0;

    // Конвертер зовёт их по Converter::live.
    friend struct Converter;
    uint16_t alloc_instrument();
    bool on_new_instrument(uint16_t song_inst);
    uint16_t alloc_sample(uint16_t bank_sample);
    void on_sample(uint16_t song_inst, uint16_t bank_sample);

    // Отдать давние записи, на которые не ссылается ни один живой keymap,
    // пока свободных и уходящих меньше kLiveRecordReserve; one_more -
    // хотя бы одну и при полном запасе.
    void retire_records(bool one_more = false);

    bool slot_live(uint16_t slot) const;
    // Звучащие слоты битами: одним проходом по каналам трекера.
    void sounding_slots(uint32_t (&mask)[kLiveMaxInstruments / 32u]) const;
    // Дольше всех не звучавший живой инструмент, не except; 0xffff - нет.
    uint16_t pick_victim(uint16_t except) const;
    void evict(uint16_t slot);
    bool build(uint16_t slot);
    static constexpr uint16_t kNoEnvelope = 0xffff;
    bool better_free_place(uint16_t i, uint16_t pick) const;
    const model::Envelope* envelope_acquire(uint16_t bank_envelope);
    void envelope_release(const model::Envelope* env);
    void release_envelopes(const model::Instrument& ins);
    model::KeymapRange* keymap_alloc(uint16_t count, uint16_t building);
    void keymap_compact(uint16_t building);
    model::Envelope* envelope_at(uint32_t i) const { return reinterpret_cast<model::Envelope*>(envelope_pool_ + i * envelope_stride_); }

    Converter* cv_            = nullptr;
    model::Song* song_        = nullptr;
    memory::TrackMemory* mem_ = nullptr;
    RequestFn request_        = nullptr;
    RetireFn retire_          = nullptr;
    void* user_               = nullptr;
    // Записи сэмплов: сэмпл банка (kNoSample - свободна), состояние, строка
    // последнего звучания. Уходящая ждёт record_retired.
    uint16_t* record_bank_ = nullptr;
    // Состояние записи сэмпла; Free = 0 - записи свободны после arena_new.
    enum class RecordState : uint8_t { Free = 0, Used, Leaving };
    RecordState* record_state_         = nullptr;
    uint32_t* record_row_              = nullptr;
    uint16_t records_free_             = 0;
    uint16_t records_leaving_          = 0;
    uint32_t row_                      = 0;
    uint32_t ticks_per_second_rounded_ = 0;
    // Идёт упреждающая подготовка: заведённое сейчас заведено заранее.
    bool in_prefetch_ = false;
    LoadStats stats_{};
    // Счётчики телеметрии (смысл - у геттеров выше), сброс в begin одним
    // присваиванием.
    struct LiveCounters {
        uint32_t instruments_failed     = 0;
        uint32_t samples_capped         = 0;
        uint32_t instruments_evicted    = 0;
        uint32_t records_retired        = 0;
        uint32_t instruments_built      = 0;
        uint32_t records_allocated      = 0;
        uint32_t instruments_late       = 0;
        uint32_t records_late           = 0;
        uint32_t records_retired_recent = 0;
        uint32_t keymap_visits          = 0;
        uint32_t retire_calls           = 0;
        uint32_t retire_keymap_visits   = 0;
        uint32_t retire_record_visits   = 0;
    };
    LiveCounters counters_;
    // Строка, когда инструмент звучал последним (нота взяла его сэмпл).
    uint32_t last_row_[kLiveMaxInstruments] = {};

    // Пул огибающих: место, номер огибающей банка (kNoIndex - пусто), число
    // инструментов на месте и когда место освободилось (занимать давно
    // освобождённые: доигрывающий хвост ещё держит недавнее).
    // Места огибающих по envelope_stride_ байт: заголовок и столько точек,
    // сколько у самой длинной огибающей банка.
    uint8_t* envelope_pool_   = nullptr;
    uint16_t envelope_stride_ = 0;
    uint16_t* envelope_bank_  = nullptr;
    uint8_t* envelope_refs_   = nullptr;
    uint32_t* envelope_freed_ = nullptr;
    uint32_t envelope_clock_  = 0;

    model::KeymapRange* keymap_pool_ = nullptr;
    uint32_t keymap_used_            = 0;
};

} // namespace soundsinth::midi
