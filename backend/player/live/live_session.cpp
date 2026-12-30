// SPDX-License-Identifier: MIT
#include "player/live/live_session.h"

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <type_traits>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/config.h"
#include "core/midi/midi.h"
#include "core/midi/midi_live.h"
#include "core/memory/sample_cache_catalog.h"
#include "core/memory/track_memory.h"
#include "core/midi/live_stream.h"
#include "core/midi/live_sysex.h"

#include "player/state/playback.h"
#include "player/state/track.h"
#include "player/live/live_requests.h"
#include "player/load/progressive_loader.h" // SamplesInUse

namespace player::live {

namespace {

using soundsinth::model::PatternCell;

// Сколько сообщений подряд считать осмысленным потоком. Одно бывает от
// случайной записи в порт A: игры дёргают его под шум и бипер.
constexpr uint32_t kStartEvents = 3;

// История записи сэмпла: что с ней случилось в последний раз и на какой
// строке. По ней разбирается молчащая нота - PCM не прочитан вовремя или
// уже выброшен. Строка живого режима равна тику, 10 мс.
enum RecState : uint8_t { kRecNothing = 0, kRecAsked = 1, kRecRead = 2, kRecDropped = 3 };

// Счёт сеанса. Обнуляется целиком на входе в режим.
struct SessionStats {
    uint32_t retired      = 0;
    uint32_t loaded       = 0; // сэмплов прочитано из флеша за сеанс
    uint32_t load_repeats = 0; // заказов на уже резидентный сэмпл
    uint32_t load_failed  = 0;
    // История записей по номеру: RecState и строка.
    uint8_t rec_state[soundsinth::midi::kLiveMaxSamples] = {};
    uint16_t rec_row[soundsinth::midi::kLiveMaxSamples]  = {};
    // Очередь чтения: сколько заказов ждёт, сколько ждал самый давний и
    // во что обходится само чтение. По ним видно, опаздывает подготовка или
    // последовательное чтение не успевает за упреждением.
    uint32_t read_queue_peak    = 0;
    uint32_t read_wait_max_rows = 0;
    uint32_t read_wait_sum_rows = 0;
    uint32_t read_count         = 0;
    uint32_t read_us_max        = 0;
    uint32_t read_us_sum        = 0;
    uint32_t missing_seen       = 0; // сколько молчащих нот уже разобрано
    uint32_t missing_asked      = 0;
    uint32_t missing_read       = 0;
    uint32_t missing_dropped    = 0;
    uint32_t missing_unknown    = 0;
    // Цена живой строки внутри тика движка.
    uint32_t rows       = 0;
    uint32_t row_us_sum = 0;
    uint32_t row_us_max = 0;
    // Что делала самая дорогая строка.
    uint32_t worst_built   = 0;
    uint32_t worst_evicted = 0;
    uint32_t worst_records = 0;
    uint32_t worst_retire  = 0;
};
// Обнуление - memset: присваивание SessionStats{} строило бы временный
// объект (1.2 КБ) на стеке app_task. Приведение к void* - для
// -Wclass-memaccess: у полей инициализаторы, тип не тривиален, но
// тривиально копируем, и нули ему годятся.
static_assert(std::is_trivially_copyable_v<SessionStats>, "SessionStats is cleared with memset");

// Приём: разбор записей в порт A AY, очередь с упреждением, живая песня и
// заказы PCM.
struct State {
    soundsinth::midi::LiveMidi live;
    soundsinth::midi::LiveStream stream;
    LiveRequestRing requests;
    // Возврат записей сэмплов: тик движка просит, подгрузка выбрасывает PCM и
    // подтверждает. Подтверждать сразу нельзя - номер займёт другой сэмпл
    // банка, PCM перепишется под играющим голосом.
    LiveRequestRing retire_asked;
    LiveRequestRing retire_done;
    uint32_t retire_pending[(soundsinth::midi::kLiveMaxSamples + 31u) / 32u] = {};

    uint32_t retire_waiting = 0; // ждут, пока голоса их отпустят
    // Нехватка PSRAM: подгрузка просит тик отдать запись (free_pcm) и
    // повторяет отказавшую, когда отдача вернула страницы.
    std::atomic<bool> pcm_short{false};
    bool retry_armed     = false; // повтор ждёт; нуль .bss - повтора нет
    uint16_t retry       = 0;     // отказавший по памяти сэмпл, ждёт отдачи записи
    uint32_t retry_after = 0;     // stats.retired на момент отказа
    // Пишет Core0 (session_begin/session_end), читает и Core1: поднимается
    // последним шагом session_begin, после обнуления счётчиков.
    std::atomic<bool> active{false};
    uint32_t seen_events  = 0;     // сообщений до включения режима
    bool no_bank_reported = false; // об отсутствии банка сказано
    uint32_t started_ms   = 0;
    soundsinth::midi::SysexTracker sysex;
    SessionStats stats;
    uint32_t now_ms = 0; // время разбора: метка событий очереди
};

State s_state;
const LiveInput* s_input = nullptr; // источник событий, ставит прошивка

// Заказ PCM из тика движка: только положить номер в кольцо. Тянуть прогон
// из флеша здесь нельзя - это миллисекунды под звуком.
void on_request(void* user, uint16_t song_sample) {
    auto* st = static_cast<State*>(user);
    st->requests.push(song_sample);
    if (song_sample < soundsinth::midi::kLiveMaxSamples) {
        st->stats.rec_state[song_sample] = kRecAsked;
        st->stats.rec_row[song_sample]   = static_cast<uint16_t>(st->stats.rows);
    }
    if (st->requests.pending() > st->stats.read_queue_peak) st->stats.read_queue_peak = st->requests.pending();
}

// Возврат записи просит тик движка; выбросить PCM и подтвердить - за подгрузкой:
// пока запись держит хоть один голос, её страницы трогать нельзя.
void on_retire(void* user, uint16_t song_sample) {
    static_cast<State*>(user)->retire_asked.push(song_sample);
}

// Сообщение источника - в очередь с упреждением, SysEx - в разбор SysEx.
// В SRAM: зовутся из разбора источника в тике движка.
void SOUNDSINTH_HOT_PATH(sink_event)(void* user, uint8_t status, uint8_t d1, uint8_t d2) {
    auto* st = static_cast<State*>(user);
    st->stream.push(st->now_ms, status, d1, d2);
}

void SOUNDSINTH_HOT_PATH(sink_sysex)(void* user, const uint8_t* body, uint32_t len) {
    auto* st = static_cast<State*>(user);
    st->sysex.apply(body, len, st->now_ms, st->stream);
}

// Источник -> очередь. Возвращает, сколько сообщений разобрано.
uint32_t SOUNDSINTH_HOT_PATH(drain_tap_to_stream)(uint32_t now_ms) {
    if (s_input == nullptr) return 0;
    s_state.now_ms = now_ms;
    static const LiveSink kSink{&s_state, &sink_event, &sink_sysex};
    return s_input->drain(s_input->user, &kSink);
}

void drain_tap_discard() {
    if (s_input != nullptr) s_input->drain(s_input->user, nullptr);
}

// Держит ли сэмпл живой голос: карту публикует движок раз в тик. За
// пределом карты - занят.
constexpr load::SamplesInUse kLiveInUse{state::g_samples_in_use, state::kSamplesInUseBits};

// Просьба о памяти трека и подтверждение - одно слово (SRAM). Core0 просит и
// снимает, Core1 подтверждает только живую просьбу сравнением с обменом:
// с двумя флагами выход из режима между проходами Core1 даёт подтверждение
// снятой просьбе.
enum : uint8_t { kMemIdle, kMemAsked, kMemGranted };
std::atomic<uint8_t> s_mem{kMemIdle};

// Очередь и разбор - с нуля: хвост прошлого потока (note-on без note-off,
// кадр посреди байта) не выйдет в следующем сеансе разом. Читатель снесён
// или не запускался.
void forget_stream() {
    s_state.stream.clear();
    if (s_input != nullptr) s_input->reset(s_input->user);
    s_state.sysex.begin();
}
} // namespace

void set_input(const LiveInput& in) {
    s_input = &in;
}

// В SRAM: цикл Core1 зовёт на каждом обороте, из флеша строка вытесняла бы из
// кэша XIP код звука.
bool SOUNDSINTH_HOT_PATH(session_active)() {
    return s_state.active.load(std::memory_order_relaxed);
}

void* row_user() {
    return &s_state;
}

const PatternCell* SOUNDSINTH_HOT_PATH(live_row)(void* user) {
    auto* st          = static_cast<State*>(user);
    const uint32_t t0 = platform::mono_us();
    // Что строка успела сделать - снимком до и после: по одному времени не
    // видно, на что оно ушло.
    const uint32_t built0   = st->live.instruments_built();
    const uint32_t evicted0 = st->live.instruments_evicted();
    const uint32_t records0 = st->live.records_allocated();
    const uint32_t retire0  = st->live.retire_calls();
    const uint32_t now      = platform::mono_ms();
    // Подтверждения возврата: PCM записи уже выброшен, номер свободен.
    uint16_t done = 0;
    while (st->retire_done.pop(done)) {
        st->live.record_retired(done);
    }
    if (st->pcm_short.exchange(false, std::memory_order_acq_rel)) st->live.free_pcm();
    drain_tap_to_stream(now);
    const PatternCell* row = st->stream.tick(now);
    // Живая строка идёт внутри тика движка, и её цена в max_tick_us не
    // отделена от голосов. Считаем отдельно: строит инструменты и заводит
    // записи сэмплов именно она.
    const uint32_t dt     = platform::mono_us() - t0;
    st->stats.row_us_sum += dt;
    ++st->stats.rows;
    if (dt > st->stats.row_us_max) {
        st->stats.row_us_max    = dt;
        st->stats.worst_built   = st->live.instruments_built() - built0;
        st->stats.worst_evicted = st->live.instruments_evicted() - evicted0;
        st->stats.worst_records = st->live.records_allocated() - records0;
        st->stats.worst_retire  = st->live.retire_calls() - retire0;
    }
    return row;
}

void scan_stream_before_session(uint32_t now_ms) {
    if (s_state.active.load(std::memory_order_relaxed)) return;
    if (!state::g_banks_ready.load(std::memory_order_acquire)) {
        drain_tap_discard();
        return;
    }
    // Банк во флеше живому режиму нужен весь: сэмплы он тянет только
    // оттуда, а появиться на ходу банк не может. Записи в порт A AY всё
    // равно разбираются, иначе кольцо переполнялось бы, а строка печатается
    // один раз - проход цепочки идёт раз в несколько миллисекунд.
    if (!state::g_flash_bank.valid()) {
        drain_tap_discard();
        if (!s_state.no_bank_reported) {
            s_state.no_bank_reported = true;
            debug_log("live: no bank in flash, live MIDI unavailable\n");
        }
        return;
    }
    // Кладём в очередь сразу: события, по которым режим и распознан (обычно
    // выбор банка и программы), нужны песне - иначе первые ноты звучат не тем
    // или молчат.
    s_state.seen_events += drain_tap_to_stream(now_ms);
}

// События считаются только при банке во флеше (scan_stream_before_session).
bool stream_detected() {
    return !s_state.active.load(std::memory_order_relaxed) && s_state.seen_events >= kStartEvents;
}

uint32_t silent_ms(uint32_t now_ms) {
    return s_state.active.load(std::memory_order_relaxed) ? s_state.stream.silent_ms(now_ms) : 0;
}

// Рукопожатие передачи памяти. Просьбу ставит Core0, подтверждение -
// Core1; снимает оба выход из режима.
void track_memory_request() {
    uint8_t idle = kMemIdle;
    s_mem.compare_exchange_strong(idle, kMemAsked, std::memory_order_acq_rel);
}

// В SRAM: цикл Core1 зовёт на каждом обороте, из флеша строка вытесняла бы из
// кэша XIP код звука.
bool SOUNDSINTH_HOT_PATH(track_memory_requested)() {
    return s_mem.load(std::memory_order_acquire) == kMemAsked;
}

void track_memory_grant() {
    uint8_t asked = kMemAsked;
    s_mem.compare_exchange_strong(asked, kMemGranted, std::memory_order_acq_rel);
}

bool track_memory_granted() {
    return s_mem.load(std::memory_order_acquire) == kMemGranted;
}

SOUNDSINTH_COLD bool session_begin(uint32_t now_ms) {
    if (!state::g_flash_bank.valid()) {
        debug_log("live: no bank in flash, live mode impossible\n");
        return false;
    }
    soundsinth::memory::track_memory_reset_for_new_track(state::g_track_memory);
    s_state.requests.clear();
    s_state.retire_asked.clear();
    s_state.retire_done.clear();
    std::memset(s_state.retire_pending, 0, sizeof(s_state.retire_pending));
    s_state.retire_waiting = 0;
    s_state.pcm_short.store(false, std::memory_order_relaxed);
    s_state.retry_armed = false;
    // Строка = тик: у живого потока сетки нет, и задержку ноты внутри строки
    // выписывать некуда.
    const char* err = s_state.live.begin(state::g_song, state::g_track_memory, state::g_flash_bank,
                                         /*ticks_per_row=*/1, SOUNDSINTH_LIVE_MIDI_TEMPO, &on_request, &on_retire, &s_state);
    if (err != nullptr) {
        debug_logf("live: live song could not be built: %s\n", err);
        return false;
    }
    s_state.stream.begin(&s_state.live, SOUNDSINTH_LIVE_MIDI_LOOKAHEAD_MS);
    s_state.started_ms = now_ms;
    std::memset(static_cast<void*>(&s_state.stats), 0, sizeof(s_state.stats));
    if (s_input != nullptr) s_input->begin(s_input->user);
    s_state.seen_events = 0;
    s_state.sysex.begin();
    // Состояние транспорта осталось бы от файла, который живой режим снёс,
    // а снимает его только загрузка следующего - и живой сеанс молчал бы с
    // первой секунды. Признак "трек доиграл" гасит выход затуханием, на
    // паузе микшер отдаёт нули, не зовя источники, а перемотка прокрутила
    // бы тики. Живому сеансу ни одно из них не нужно.
    state::reset_transport();
    s_state.active.store(true, std::memory_order_release);
    debug_logf("live: mode on, bank %s, lookahead %u ms\n", state::g_flash_bank.header->name, static_cast<unsigned>(SOUNDSINTH_LIVE_MIDI_LOOKAHEAD_MS));
    return true;
}

SOUNDSINTH_COLD void session_end() {
    // Счётчик событий сбрасывается всегда, даже когда режим так и не
    // включился: иначе неудавшийся вход оставляет счётчик за порогом,
    // и цикл пробует войти каждые пять миллисекунд, заливая журнал.
    s_state.seen_events = 0;
    s_mem.store(kMemIdle, std::memory_order_release);
    if (!s_state.active.load(std::memory_order_relaxed)) return;
    debug_logf("live: mode off, samples from flash %" PRIu32 " (repeats %" PRIu32 ", failures %" PRIu32 "), events lost %" PRIu32 ", requests lost %" PRIu32
               "\n",
               s_state.stats.loaded, s_state.stats.load_repeats, s_state.stats.load_failed, s_state.stream.lost(), s_state.requests.lost());
    s_state.active.store(false, std::memory_order_relaxed);
    forget_stream();
}

SOUNDSINTH_COLD void session_reset() {
    // session_end забывает поток сама, но только у включённого режима.
    const bool was_active = s_state.active.load(std::memory_order_relaxed);
    session_end();
    if (!was_active) forget_stream();
}

bool SOUNDSINTH_HOT_PATH(serve_requests)() {
    if (!s_state.active.load(std::memory_order_acquire)) return false;
    bool worked = false;
    // Просьбы вернуть запись: копим, пока сэмпл держат голоса.
    uint16_t leaving = 0;
    while (s_state.retire_asked.pop(leaving)) {
        if (leaving < soundsinth::midi::kLiveMaxSamples) {
            s_state.retire_pending[leaving / 32u] |= 1u << (leaving % 32u);
            ++s_state.retire_waiting;
        }
    }
    // По словам маски и только когда есть что возвращать. Побитовый обход всех
    // 384 слотов стоит около 18 мкс на каждом проходе цикла Core1, а обычное
    // состояние - возвращать нечего.
    constexpr uint16_t kRetireWords = (soundsinth::midi::kLiveMaxSamples + 31u) / 32u;
    for (uint16_t w = 0; s_state.retire_waiting != 0 && w < kRetireWords; ++w) {
        // Сдвигом, а не счётом младших нулей: __builtin_ctz есть не у всех
        // компиляторов проекта, а выигрыш и так в пропуске нулевых слов.
        uint32_t bits = s_state.retire_pending[w];
        for (uint16_t b = 0; bits != 0; ++b, bits >>= 1) {
            if ((bits & 1u) == 0) continue;
            const uint16_t r = static_cast<uint16_t>(w * 32u + b);
            if (kLiveInUse.is_busy(r)) continue; // голос ещё читает страницы
            if (auto* entry = soundsinth::memory::sample_cache_find(state::g_track_memory.sample_cache, r)) {
                soundsinth::memory::sample_cache_evict(state::g_track_memory.sample_cache, state::g_track_memory.psram, entry);
            }
            s_state.retire_pending[r / 32u] &= ~(1u << (r % 32u));
            --s_state.retire_waiting;
            ++s_state.stats.retired;
            s_state.stats.rec_state[r] = kRecDropped;
            s_state.stats.rec_row[r]   = static_cast<uint16_t>(s_state.stats.rows);
            s_state.retire_done.push(r);
            if (s_state.retry_armed && r == s_state.retry) s_state.retry_armed = false; // номер займёт другой сэмпл
            worked = true;
        }
    }
    if (s_state.live.wants_delay_line()) s_state.live.take_delay_line(state::g_track_memory);
    // Отказ по памяти - первым, как только отдача записи что-то вернула.
    uint16_t index = 0;
    bool again     = s_state.retry_armed && s_state.stats.retired != s_state.retry_after;
    if (again) {
        index               = s_state.retry;
        s_state.retry_armed = false;
    } else if (s_state.retry_armed) {
        // Отказавший ещё ждёт отдачи: следующий заказ тоже не влез бы и
        // затёр бы его номер. Заказы ждут в кольце.
        return worked;
    }
    for (; again || s_state.requests.pop(index); again = false) {
        // Заказ приходит на каждую ноту, а сэмпл чаще всего уже лежит: считаем
        // это отдельно, иначе по логу не видно, сколько флеша прочитано на
        // самом деле.
        if (soundsinth::memory::sample_cache_find(state::g_track_memory.sample_cache, index) != nullptr) {
            ++s_state.stats.load_repeats;
            continue;
        }
        const uint32_t t0  = platform::mono_us();
        const char* reason = nullptr;
        const bool done    = soundsinth::midi::load_sample_from_bank(state::g_track_memory, state::g_flash_bank, state::g_song, index, &reason);
        const uint32_t dt  = platform::mono_us() - t0;
        if (done) {
            ++s_state.stats.loaded;
            s_state.stats.read_us_sum += dt;
            ++s_state.stats.read_count;
            if (dt > s_state.stats.read_us_max) s_state.stats.read_us_max = dt;
            if (index < soundsinth::midi::kLiveMaxSamples) {
                // Сколько заказ пролежал в очереди: строка живого режима - тик,
                // 10 мс, так что это прямо сравнимо с упреждением. Считается до
                // перезаписи rec_row и только по живому заказу: у выброшенного
                // между заказом и чтением там уже строка выброса, и среднее
                // от него врало бы.
                if (s_state.stats.rec_state[index] == kRecAsked) {
                    const uint16_t waited             = static_cast<uint16_t>(static_cast<uint16_t>(s_state.stats.rows) - s_state.stats.rec_row[index]);
                    s_state.stats.read_wait_sum_rows += waited;
                    if (waited > s_state.stats.read_wait_max_rows) s_state.stats.read_wait_max_rows = waited;
                }
                s_state.stats.rec_state[index] = kRecRead;
                s_state.stats.rec_row[index]   = static_cast<uint16_t>(s_state.stats.rows);
            }
        } else {
            // Первый отказ за сеанс - строкой с причиной и числами:
            // кончились страницы, полон каталог и сбой чтения
            // банка лечатся по-разному, а счётчик load_failed их не различает.
            if (s_state.stats.load_failed == 0) {
                // Коротко: с самой длинной причиной строка занимает 180 байт
                // из 192 буфера debug_logf.
                debug_logf("live: record %u not read: %s [pages %" PRIu32 ", slots %" PRIu32 "/%u]\n", index, reason != nullptr ? reason : "?",
                           soundsinth::memory::psram_free_page_count(state::g_track_memory.psram),
                           soundsinth::memory::sample_cache_used_count(state::g_track_memory.sample_cache),
                           static_cast<unsigned>(soundsinth::memory::kSampleCacheCatalogCapacity));
            }
            ++s_state.stats.load_failed;
            // Не хватило памяти: тик отдаст запись, отказавшая повторится.
            if (reason == soundsinth::midi::kSamplesDoNotFit || reason == soundsinth::memory::kSampleCatalogFull) {
                s_state.retry       = index;
                s_state.retry_armed = true;
                s_state.retry_after = s_state.stats.retired;
                s_state.pcm_short.store(true, std::memory_order_release);
            }
        }
        // Один сэмпл за проход: чтение прогона - миллисекунды, а между ними
        // цикл обслуживает шину. Остальные заказы ждут в кольце.
        return true;
    }
    return worked;
}

SOUNDSINTH_COLD void note_missing(const soundsinth::engine::TrackerEngine& engine) {
    if (!s_state.active.load(std::memory_order_relaxed)) return;
    const uint32_t total = engine.triggers_without_sample();
    if (total == s_state.stats.missing_seen) return;
    // Кольцо движка короткое: пачку длиннее него разберём с конца, остальное
    // сосчитаем неизвестными - по крайней мере число сойдётся.
    uint32_t from = s_state.stats.missing_seen;
    if (total - from > soundsinth::engine::TrackerEngine::kMissingRing) {
        s_state.stats.missing_unknown += total - from - soundsinth::engine::TrackerEngine::kMissingRing;
        from                           = total - soundsinth::engine::TrackerEngine::kMissingRing;
    }
    for (uint32_t n = from; n != total; ++n) {
        const uint16_t rec = engine.missing_sample(n);
        if (rec >= soundsinth::midi::kLiveMaxSamples) {
            ++s_state.stats.missing_unknown;
            continue;
        }
        const uint8_t what = s_state.stats.rec_state[rec];
        const uint16_t ago = static_cast<uint16_t>(static_cast<uint16_t>(s_state.stats.rows) - s_state.stats.rec_row[rec]);
        const char* name   = "not requested";
        switch (what) {
            case kRecAsked:
                name = "requested, not read";
                ++s_state.stats.missing_asked;
                break;
            case kRecRead:
                name = "read";
                ++s_state.stats.missing_read;
                break;
            case kRecDropped:
                name = "dropped";
                ++s_state.stats.missing_dropped;
                break;
            default:
                ++s_state.stats.missing_unknown;
                break;
        }
        // Первые kMissingLogFirst разбираем поимённо, дальше только
        // счётчиками: нот бывает десятки, а кольцо лога невелико.
        constexpr uint32_t kMissingLogFirst = 8;
        if (n < kMissingLogFirst) {
            debug_logf("live: note silent, record %u - %s %u rows ago\n", static_cast<unsigned>(rec), name, static_cast<unsigned>(ago));
        }
    }
    s_state.stats.missing_seen = total;
}

void ay_tap_log_stats() {
    if (s_input != nullptr) s_input->log(s_input->user, false, s_state.seen_events);
}

SOUNDSINTH_COLD void session_log_stats() {
    if (!s_state.active.load(std::memory_order_relaxed)) return;
    const uint32_t now                    = platform::mono_ms();
    const soundsinth::midi::LoadStats& st = s_state.live.stats();
    // Свой буфер: строка длиннее 192 байт буфера debug_logf. Размер - по
    // худшему случаю: текст 260 байт и двенадцать чисел по десять цифр.
    char line[384];
    std::snprintf(line, sizeof(line),
                  "live: %" PRIu32 " s, samples from flash %" PRIu32 " (repeats %" PRIu32 ", failures %" PRIu32 "), instruments %u, evicted %" PRIu32
                  ", queued %" PRIu32 ", lost events %" PRIu32 "/requests %" PRIu32 ", records retired %" PRIu32 " (waiting %" PRIu32 "), silence %" PRIu32
                  " ms\n",
                  (now - s_state.started_ms) / 1000u, s_state.stats.loaded, s_state.stats.load_repeats, s_state.stats.load_failed,
                  static_cast<unsigned>(state::g_song.instrument_count), s_state.live.instruments_evicted(), s_state.stream.pending(), s_state.stream.lost(),
                  s_state.requests.lost(), s_state.stats.retired, s_state.retire_waiting, s_state.stream.silent_ms(now));
    debug_log(line);
    // Потери раскладки: из-за них нота не звучит или звучит не тем.
    std::snprintf(line, sizeof(line),
                  "live: notes without a zone %" PRIu32 ", over the cap %" PRIu32 ", channel steals %" PRIu32 ", note-off without delay %" PRIu32
                  ", vibrato %" PRIu32 ", instrument not placed %" PRIu32 ", layer without a record %" PRIu32 "\n",
                  st.notes_no_zone, st.notes_over_cap, st.steals, st.off_delay_lost, st.vib_lost, s_state.live.instruments_failed(),
                  s_state.live.samples_capped());
    debug_log(line);
    // Байты и ошибки кадра - от самого разборщика: без них "поток идёт, а
    // нот нет" не отличить от сбоя на линии и от промаха keymap.
    if (s_input != nullptr) s_input->log(s_input->user, true, 0);
    debug_logf("live: reverb %s\n", s_state.live.reverb_used() ? "on" : "silent (no CC91)");
    // Живая строка внутри тика движка: её цена растёт с числом инструментов,
    // а не с числом голосов - в max_tick_us это не видно.
    std::snprintf(line, sizeof(line),
                  "live: row - peak %" PRIu32 " us, mean %" PRIu32 " us over %" PRIu32 " rows; keymap %" PRIu32 ", record retires %" PRIu32
                  " times (keymap %" PRIu32 ", records %" PRIu32 ")\n",
                  s_state.stats.row_us_max, s_state.stats.rows ? s_state.stats.row_us_sum / s_state.stats.rows : 0u, s_state.stats.rows,
                  s_state.live.keymap_visits(), s_state.live.retire_calls(), s_state.live.retire_keymap_visits(), s_state.live.retire_record_visits());
    debug_log(line);
    debug_logf("live: worst row - instruments %" PRIu32 " (evicted %" PRIu32 "), records %" PRIu32 ", retires %" PRIu32 "; prepare deferred %" PRIu32
               " times\n",
               s_state.stats.worst_built, s_state.stats.worst_evicted, s_state.stats.worst_records, s_state.stats.worst_retire, s_state.stream.deferred());
    // Молчащая нота: заведено не заранее, а на её же тике - PCM заказать
    // поздно; либо запись отдали, пока нота на неё ехала.
    debug_logf("live: missed the lookahead - instruments %" PRIu32 ", records %" PRIu32 "; fresh records retired %" PRIu32 "\n",
               s_state.live.instruments_late(), s_state.live.records_late(), s_state.live.records_retired_recent());
    // Подготовка отстаёт или чтение не успевает за упреждением.
    std::snprintf(line, sizeof(line),
                  "live: lookahead - note margin min %" PRIu32 " ms, just in time %" PRIu32 " times; read queue peak %" PRIu32 ", request waited max %" PRIu32
                  " rows (mean %" PRIu32 "), read max %" PRIu32 " us (mean %" PRIu32 ")\n",
                  s_state.stream.prefetch_lead_min_ms() == soundsinth::midi::LiveStream::kLeadNotMeasured ? 0u : s_state.stream.prefetch_lead_min_ms(),
                  s_state.stream.prefetch_tight(), s_state.stats.read_queue_peak, s_state.stats.read_wait_max_rows,
                  s_state.stats.read_count ? s_state.stats.read_wait_sum_rows / s_state.stats.read_count : 0u, s_state.stats.read_us_max,
                  s_state.stats.read_count ? s_state.stats.read_us_sum / s_state.stats.read_count : 0u);
    debug_log(line);
    if (s_state.stats.missing_seen != 0) {
        debug_logf(
            "live: silent notes %" PRIu32 " - record requested but not read %" PRIu32 ", read %" PRIu32 ", dropped %" PRIu32 ", not requested %" PRIu32 "\n",
            s_state.stats.missing_seen, s_state.stats.missing_asked, s_state.stats.missing_read, s_state.stats.missing_dropped, s_state.stats.missing_unknown);
    }
    if (s_state.sysex.drum_changes() != 0 || s_state.sysex.volume_changes() != 0 || s_state.sysex.effect_changes() != 0) {
        debug_logf("live: SysEx - channel drum flag %" PRIu32 ", master volume %" PRIu32 ", effect params %" PRIu32 "\n", s_state.sysex.drum_changes(),
                   s_state.sysex.volume_changes(), s_state.sysex.effect_changes());
    }
}

} // namespace player::live
