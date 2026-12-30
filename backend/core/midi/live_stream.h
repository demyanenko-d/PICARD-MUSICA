// SPDX-License-Identifier: MIT
#pragma once

// Поток живого MIDI: очередь событий с отметкой времени и строка на тик.
//
// События кладёт разбор потока (порт MIDI или подслушанный порт A AY), а
// забирает рендер - но не сразу, а с упреждением: событие ждёт в очереди
// заданное время, и за эту фору инструмент строится, а PCM его сэмплов
// успевает доехать из флеша. Нота, чей сэмпл ещё едет, молчала бы.
//
// Кольцо - на одного писателя и одного читателя:
// стороны живут на разных ядрах. Упреждающий проход и разбор строки - у
// читателя, чтобы живую песню (инструменты, записи сэмплов) трогала одна
// сторона.

#include <atomic>
#include <cstdint>

#include "core/config.h"
#include "core/engine_tick.h"
#include "core/midi/midi_codes.h"
#include "core/midi/midi_live.h"

namespace soundsinth::midi {

// Событие потока: время прибытия и три байта сообщения канала.
struct StampedEvent {
    uint32_t at_ms = 0;
    uint8_t status = 0;
    uint8_t d1     = 0;
    uint8_t d2     = 0;
};

// Ёмкость кольца: в очереди ждут все события, пришедшие за фору и тик.
// Линия 31250 бод (порт A AY - около 31400), кадр 8N1 - 3125 байт в
// секунду. При running status смена программы и давление канала - один
// байт, то есть до 3.2 события на миллисекунду.
inline constexpr uint32_t kLiveStreamPerMs    = 4; // 3.2 вверх до целого
inline constexpr uint32_t kLiveStreamNeeded   = (SOUNDSINTH_LIVE_MIDI_LOOKAHEAD_MS + engine_tick_ms(SOUNDSINTH_LIVE_MIDI_TEMPO)) * kLiveStreamPerMs;
inline constexpr uint32_t kLiveStreamCapacity = 512;
// Построек инструмента за строку. Девять построек с вытеснением за строку на
// плате - 4.2 мс при тике 10 мс и три провала буфера; такие пачки шлёт смена
// программ на всех каналах при смене трека. Остаток ждёт следующих строк,
// неготовый инструмент нота строит на своём тике.
inline constexpr uint32_t kLiveBuildsPerRow = 2;
// Запас меньше этого - подготовка успела впритык: PCM такой ноты обязан
// доехать за считаные тики, а чтение сэмпла из флеша стоит 2 мс типичное и
// 13 мс самое большое.
inline constexpr uint32_t kLeadTightMs = 30;
static_assert((kLiveStreamCapacity & (kLiveStreamCapacity - 1)) == 0, "the capacity is a power of two: the index is a mask");
static_assert(kLiveStreamCapacity >= kLiveStreamNeeded, "the lookahead does not fit the ring: events will be lost");

class LiveStream {
public:
    // live уже начат (LiveMidi::begin). lookahead_ms - фора событию.
    // Накопленное в очереди сохраняется: по этим событиям режим и распознан,
    // а песне они нужны (выбор банка, программы, первые ноты).
    void begin(midi::LiveMidi* live, uint32_t lookahead_ms) {
        live_          = live;
        lookahead_ms_  = lookahead_ms;
        prefetched_    = read_.load(std::memory_order_relaxed); // упреждение - заново по всей очереди
        lost_          = 0;
        deferred_      = 0;
        lead_min_ms_   = kLeadNotMeasured;
        lead_tight_    = 0;
        last_event_ms_ = 0;
        ticking_       = false;
        for (uint32_t c = 0; c < kChannels; ++c) {
            ahead_[c]      = ProgramChoice{};
            ahead_drum_[c] = live->drum_channel(static_cast<uint8_t>(c));
        }
        ahead_mode_ = ResetKind::None;
    }

    // --- Писатель ---

    // Сообщение канала (status уже с каналом). false - кольцо полно, событие
    // потеряно: рендер не успел разобрать очередь.
    bool push(uint32_t at_ms, uint8_t status, uint8_t d1, uint8_t d2) {
        const uint32_t w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) >= kLiveStreamCapacity) {
            ++lost_;
            return false;
        }
        StampedEvent& e = ring_[w & (kLiveStreamCapacity - 1)];
        e.at_ms         = at_ms;
        e.status        = status;
        e.d1            = d1;
        e.d2            = d2;
        write_.store(w + 1, std::memory_order_release);
        return true;
    }

    uint32_t lost() const { return lost_; }

    // --- Читатель ---

    // Строка этого тика: события, чья фора истекла. Перед этим - упреждающий
    // проход по ещё не сыгранным: их инструменты и сэмплы заказываются сейчас.
    const model::PatternCell* tick(uint32_t now_ms) {
        now_ms_ = now_ms;
        if (!ticking_) {
            last_event_ms_ = now_ms;
            ticking_       = true;
        }
        prefetch_ahead();
        live_->begin_row();
        const uint32_t w = write_.load(std::memory_order_acquire);
        uint32_t r       = read_.load(std::memory_order_relaxed);
        while (r != w) {
            const StampedEvent& e = ring_[r & (kLiveStreamCapacity - 1)];
            // Знаковая разность: отметка события не бывает позже now, но
            // округление часов не должно превращать это в вечную фору.
            if (static_cast<int32_t>(now_ms - e.at_ms) < static_cast<int32_t>(lookahead_ms_)) break;
            live_->event(e.status, e.d1, e.d2, /*delay=*/0);
            last_event_ms_ = now_ms;
            ++r;
        }
        read_.store(r, std::memory_order_release);
        live_->finish_row();
        return live_->row();
    }

    // Сколько миллисекунд не было ни одного сыгранного события; до первого - от
    // первого тика: режим включает и SysEx, а он события не кладёт. Отметку ставит читатель, а спрашивают
    // из другой задачи: её время бывает свежее спрошенного, и беззнаковая
    // разность дала бы четыре миллиарда вместо нуля.
    uint32_t silent_ms(uint32_t now_ms) const {
        if (!ticking_) return 0;
        const int32_t d = static_cast<int32_t>(now_ms - last_event_ms_);
        return d > 0 ? static_cast<uint32_t>(d) : 0;
    }

    // Очередь пуста: события прошлого сеанса не выйдут в следующем. Зовёт
    // читатель, когда писатель стоит.
    void clear() {
        const uint32_t w = write_.load(std::memory_order_relaxed);
        read_.store(w, std::memory_order_relaxed);
        prefetched_ = w;
    }

    // Событий в очереди (ждут своей форы).
    uint32_t pending() const { return write_.load(std::memory_order_acquire) - read_.load(std::memory_order_relaxed); }

    // Сколько раз подготовка отложила остаток строки по пределу построек.
    uint32_t deferred() const { return deferred_; }

    // Докуда дошла подготовка (для проверок): не позади чтения.
    uint32_t prefetched() const { return prefetched_; }

    // Запаса не измерено: ни одна нота ещё не готовилась.
    static constexpr uint32_t kLeadNotMeasured = 0xffffffffu;
    // Наименьший запас до звука у подготовленной ноты: за него PCM обязан
    // доехать. kLeadNotMeasured - нот ещё не было.
    uint32_t prefetch_lead_min_ms() const { return lead_min_ms_; }
    // Нот, подготовленных впритык: запаса осталось меньше kLeadTightMs.
    uint32_t prefetch_tight() const { return lead_tight_; }

private:
    // Упреждение: пройти по событиям, которые ещё ждут, и подготовить их
    // ноты. Программу и банк канала ведём сами: событие смены программы
    // тоже ещё ждёт своей форы, а ноте нужна та программа, что будет к ней.
    void prefetch_ahead() {
        const uint32_t w = write_.load(std::memory_order_acquire);
        // Подготовка не отстаёт от чтения. Отложить остаток она вправе, но
        // сыгранные события готовить незачем, а их места в кольце писатель
        // уже вправе занять заново.
        const uint32_t r = read_.load(std::memory_order_relaxed);
        if (static_cast<int32_t>(prefetched_ - r) < 0) prefetched_ = r;
        const uint32_t built0 = live_->instruments_built();
        for (; prefetched_ != w; ++prefetched_) {
            const StampedEvent& e = ring_[prefetched_ & (kLiveStreamCapacity - 1)];
            if (e.status == midi::kDrumChannelStatus) {
                // Ударным канал объявляют по ходу игры, и ноте нужен тот
                // набор, который будет к ней, а не нынешний.
                if (e.d1 < kChannels) ahead_drum_[e.d1] = e.d2 != 0;
                continue;
            }
            if (e.status == midi::kResetStatus) {
                for (ProgramChoice& c : ahead_) {
                    c = ProgramChoice{};
                }
                gm_drum_default(ahead_drum_);
                ahead_mode_ = static_cast<ResetKind>(e.d1);
                continue;
            }
            const uint8_t kind = e.status & kKindMask;
            const uint8_t ch   = e.status & kChannelMask;
            if (kind == kStatusProgram) {
                ahead_[ch].select(e.d1);
            } else if (kind == kStatusControl && e.d1 == cc::kBankSelect) {
                ahead_[ch].next_bank = e.d2;
            } else if (kind == kStatusNoteOn && e.d2 != 0) {
                // Запас ноты: сколько ещё ждать её форы. Знаковая разность -
                // событие бывает и старше форы, если подготовка отстала.
                const int32_t waited   = static_cast<int32_t>(now_ms_ - e.at_ms);
                const int32_t lead     = static_cast<int32_t>(lookahead_ms_) - waited;
                const uint32_t lead_ms = lead > 0 ? static_cast<uint32_t>(lead) : 0u;
                if (lead_ms < lead_min_ms_) lead_min_ms_ = lead_ms;
                if (lead_ms < kLeadTightMs) ++lead_tight_;
                live_->prefetch_note(ahead_[ch], ahead_drum_[ch], ahead_mode_, ch, e.d1, e.d2);
                if (live_->instruments_built() - built0 >= kLiveBuildsPerRow) {
                    ++prefetched_; // это событие уже подготовлено
                    ++deferred_;
                    break;
                }
            }
        }
    }

    StampedEvent ring_[kLiveStreamCapacity];
    std::atomic<uint32_t> write_{0};
    std::atomic<uint32_t> read_{0};
    // Докуда дошло упреждение: всегда не позади read_.
    uint32_t prefetched_    = 0;
    uint32_t lost_          = 0;
    uint32_t deferred_      = 0;
    uint32_t now_ms_        = 0; // время этого тика: подготовка считает по нему запас
    uint32_t lead_min_ms_   = 0; // kLeadNotMeasured ставит begin: объект с нулями ложится в .bss
    uint32_t lead_tight_    = 0;
    uint32_t last_event_ms_ = 0;
    bool ticking_           = false; // был хоть один тик
    uint32_t lookahead_ms_  = 0;
    midi::LiveMidi* live_   = nullptr;
    // Программа, банк и ударность канала на конец очереди, а не на сыгранное.
    ProgramChoice ahead_[kChannels] = {};
    bool ahead_drum_[kChannels]     = {};
    ResetKind ahead_mode_           = ResetKind::None;
};

} // namespace soundsinth::midi
