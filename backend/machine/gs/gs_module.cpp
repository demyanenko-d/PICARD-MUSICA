// SPDX-License-Identifier: MIT
// Эмуляция General Sound: разбор принятого модуля общим загрузчиком
// трека и файла .mid расписанием MIDI, строки итога в журнал.

#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/sample_rate.h"
#include "core/tracker/load_stats.h"

#include "player/load/session_loader.h"
#include "player/state/playback.h"
#include "player/state/track.h"

#include "machine/core1_diag.h"
#include "machine/gs/gs_bridge_state.h"
#include "machine/hal/host_link.h"
#include "machine/protocol/track_meta.h"

namespace machine::gs::bridge {

namespace {

// Загрузчику - файл через раскладку.
struct RxSource {
    const uint8_t* base;
    uint16_t first_page;
    uint32_t pos;

    static uint32_t read(void* self, void* dst, uint32_t n) {
        auto* s       = static_cast<RxSource*>(self);
        auto* out     = static_cast<uint8_t*>(dst);
        uint32_t done = 0;
        while (done < n && s->pos < s_rx.len) {
            uint32_t room       = 0;
            const uint32_t at   = s_lay.place(s->pos, &room);
            const uint32_t left = s_rx.len - s->pos;
            uint32_t k          = n - done;
            if (k > room) k = room;
            if (k > left) k = left;
            std::memcpy(out + done, s->base + at, k);
            done   += k;
            s->pos += k;
        }
        return done;
    }
    static bool seek(void* self, uint32_t offset) {
        if (offset > s_rx.len) return false;
        static_cast<RxSource*>(self)->pos = offset;
        return true;
    }
    static uint32_t size(void*) { return s_rx.len; }
    // Сэмпл целиком внутри своего отрезка и с его начала - страницы приёма.
    static uint16_t pages_at(void* self, uint32_t offset, uint32_t n) {
        uint32_t room = 0, sample = RxLayout::kSamples;
        const uint32_t at  = s_lay.place(offset, &room, &sample);
        const uint32_t len = sample < RxLayout::kSamples ? s_lay.sample_bytes(sample) : 0u;
        // Байт в сэмпле, и отрезок - весь сэмпл; сэмпл с начала страницы;
        // чтение не выходит ни за сэмпл, ни за принятое.
        const bool whole_sample = sample < RxLayout::kSamples && room == len;
        const bool page_start   = (at & (soundsinth::memory::kPsramPageBytes - 1u)) == 0u;
        const bool inside       = n <= room && offset + n <= s_rx.len;
        if (!whole_sample || !page_start || !inside) return soundsinth::memory::kPsramNoPage;
        return static_cast<uint16_t>(static_cast<RxSource*>(self)->first_page + at / soundsinth::memory::kPsramPageBytes);
    }
    soundsinth::io::ByteSource as_byte_source() { return {this, &read, &seek, &size, &pages_at}; }
};

// Вторая строка модуля: сэмплы, время разбора и приём. Печатается и при
// отказе - по ней видно, лёг ли модуль целиком.
// Своим кадром: буфер строки 320 байт не лежит на стеке Core1 под разбором.
SOUNDSINTH_NOINLINE void log_module_details(uint32_t parse_ms, bool parsed) {
    const auto& ls          = soundsinth::tracker::g_tracker_load_stats;
    const uint32_t bus_lost = hal::bus_lost_port_writes() - s_stats.pio_lost_at_start;
    char m[320]; // внутри строки - причина отказа сэмпла, до 81 байта
    std::snprintf(m, sizeof(m),
                  "gs: module: samples %u, not stored %u%s%s%s, dropped %u, nonresident %u, parse %" PRIu32 " ms | ring peak %" PRIu32 " of %" PRIu32
                  ", drained once per %" PRIu32 " ms max, bus losses %" PRIu32 "\n",
                  parsed ? static_cast<unsigned>(player::state::g_song.sample_count) : 0u, static_cast<unsigned>(ls.samples_failed),
                  ls.samples_failed ? " (first: " : "", ls.samples_failed ? (ls.first_failure ? ls.first_failure : "?") : "", ls.samples_failed ? ")" : "",
                  static_cast<unsigned>(ls.samples_dropped), static_cast<unsigned>(ls.samples_nonresident), parse_ms, s_stats.ring_peak, kRingBytes,
                  s_stats.drain_gap_max_us / 1000u, bus_lost);
    debug_log(m);
    s_stats.module_started = false;
}

SOUNDSINTH_NOINLINE void log_module_short(uint32_t source_end) {
    debug_logf("gs: module NOT accepted: received %" PRIu32 " bytes, header says %" PRIu32 " - short by %" PRIu32 "\n", s_rx.len, source_end,
               source_end - s_rx.len);
}

// Сверка приёма по трём точкам одного пути: запись в порт, приём автоматом,
// укладка в буфер. Равные числа при недоборе по заголовкам означают, что
// байты не дошли до платы вовсе, а не потерялись внутри неё.
SOUNDSINTH_NOINLINE void log_stream_tally(uint32_t port_writes, uint32_t lost) {
    debug_logf("gs: stream tally: port writes %" PRIu32 ", device accepted %" PRIu32 ", stored %" PRIu32 ", ring lost %" PRIu32 "\n", port_writes,
               s_dev.stream_bytes(), s_rx.len, lost);
}

SOUNDSINTH_NOINLINE void log_module_rejected(uint32_t lost) {
    debug_logf("gs: module NOT accepted: %" PRIu32 " bytes, overflow=%d (buffer %" PRIu32 "), lost in ring %" PRIu32 ", no engine until the next load\n",
               s_rx.len, static_cast<int>(s_rx.overflow), kBufferBytes, lost);
}

SOUNDSINTH_NOINLINE void log_module_result(bool ok, const player::load::SessionLoadResult& load, uint32_t teardown_ms) {
    if (ok) {
        debug_logf("gs: module accepted, %" PRIu32 " bytes, channels %u, duration %" PRIu32 " s, engine teardown %" PRIu32 " ms\n", s_rx.len,
                   static_cast<unsigned>(player::state::g_song.channel_count), load.total_frames / soundsinth::kSampleRateHz, teardown_ms);
    } else {
        debug_logf("gs: module NOT parsed (%" PRIu32 " bytes): %s\n", s_rx.len, load.error ? load.error : "(no reason)");
    }
}

// Ожидание сноса движка: шина и карта обслуживаются, а затянувшееся
// ожидание видно в логе до того, как кончится.
constexpr uint32_t kSlowTeardownUs = 200000;

struct TeardownWait {
    uint32_t started_us;
    bool reported;
};

void serve_teardown_wait(void* user) {
    auto* w = static_cast<TeardownWait*>(user);
    serve_bus();
    if (!w->reported && platform::mono_us() - w->started_us > kSlowTeardownUs) {
        w->reported = true;
        debug_log("gs: waiting for engine teardown over 200 ms\n");
    }
}

// Итог потока: счётчики потоков и сбросов снимаются до переноса остатка
// кольца в PSRAM - поток или сброс, пришедшие за разбор, делают итог устаревшим.
struct Received {
    uint32_t streams;
    uint32_t resets;
    uint32_t lost; // байт потеряно в кольце за поток
    bool current() const { return s_parse.streams_begun == streams && s_parse.resets == resets; }
};

Received drain_received() {
    Received rx{s_parse.streams_begun, s_parse.resets, 0};
    drain_ring();
    rx.lost = s_rx.full - s_rx.full_at_begin;
    return rx;
}

// Дыра в кольце - отказ: MOD с нехваткой PCM играл бы мусором, а обратного
// давления у потока нет. true - модуль отвергнут, плеер отпущен.
bool reject_damaged(uint32_t lost) {
    if (!s_rx.overflow && s_rx.len != 0 && lost == 0) return false;
    log_module_rejected(lost);
    ++s_stats.module_fails;
    if (lost != 0) ++s_stats.fails_lost;
    if (s_rx.overflow) ++s_stats.fails_overflow;
    log_module_details(0, false);
    release_parse_hold();
    return true;
}

} // namespace

SOUNDSINTH_NOINLINE void finish_module() {
    const Received rx = drain_received();
    // Поток, начатый во время разбора, взведёт просьбу заново.
    s_mem.rx_wanted = false;
    log_stream_tally(s_stats.writes_dat - s_stats.writes_dat_at_begin, rx.lost);
    g_core1_phase.store(Core1Phase::GsModule, std::memory_order_relaxed);
    if (reject_damaged(rx.lost)) return;

    // Разбор пишет Song и память трека, которые читает движок: сначала снять
    // его. Плеер всё это время придержан (#D2). Буфер разбор читает тем же
    // кэшируемым алиасом, которым его заполнил перенос из кольца: сброс кэша не нужен.
    TeardownWait wait{platform::mono_us(), false};
    player::state::track_load_begin(&serve_teardown_wait, &wait);
    // Захват - парой со снятием в bridge_poll: резерв области уже есть с
    // прошлого потока, и try_reserve_receive_buffer запрет не берёт.
    // Без этого второй модуль подряд или модуль после сэмпла эффекта
    // оставляет запрет до загрузки трека с хоста.
    lock_engine_build();
    const uint32_t teardown_ms = (platform::mono_us() - wait.started_us) / 1000u;
    // Прежний трек снят - его модуль больше не нужен.
    drop_live();
    uint8_t* const image = gs_buffer();
    RxSource src{image, s_mem.rx.first, 0};
    player::load::SessionLoadResult load;
    // Тот же вызов, что грузит трек с карты. Своего разбора у эмуляции GS
    // нет: приходит обычный MOD, загрузчик выбирает формат по содержимому
    // (имени у потока нет).
    const uint32_t parse_started_us = platform::mono_us();
    const bool ok                   = player::load::run_session_load(src.as_byte_source(), player::state::g_track_memory, player::state::g_song, load,
                                                                     /*metadata_only=*/false);
    const uint32_t parse_ms         = (platform::mono_us() - parse_started_us) / 1000u;
    // Недобор: конец файла по его же заголовкам дальше принятого. У MOD
    // длины сэмплов точные, и это ловит третье место потери байта - очередь
    // записи шины, откуда байт до автомата не доходит и ни в одном счётчике
    // приёма не виден. Песня при этом разобрана, но части PCM в ней нет.
    const uint32_t source_end = soundsinth::tracker::g_tracker_load_stats.source_end;
    const bool short_module   = ok && source_end > s_rx.len;
    const bool good           = ok && !short_module;
    // Модуль карты звучит как у карты: её раскладка каналов и без интерполяции.
    if (ok) player::state::g_song.quirks |= soundsinth::model::kQuirkGsModule;
    if (short_module) log_module_short(source_end);
    // Новый поток или сброс за время разбора - итог не нужен: образ и
    // поколение песни не ставятся, как при брошенном приёме.
    const bool current = rx.current();
    if (!current) debug_log("gs: module result dropped - reset or new stream during the parse\n");
    const bool accepted = good && current;
    if (accepted) protocol::publish_file_info(load.total_frames, player::state::g_song);
    s_parse.module_ready = accepted;
    // Приём становится модулем трека, ужатым до принятого с добивкой: из него
    // же играют сэмплы. Следующему потоку - новый приём.
    soundsinth::memory::psram_shrink_kept(player::state::g_track_memory.psram, s_mem.rx, s_lay.laid_len(s_rx.len));
    s_mem.live = s_mem.rx;
    s_mem.rx   = soundsinth::memory::PsramBlock{};
    // Принятый модуль - источник паттернов для залитого резидента: плеер
    // просит их по номеру позиции, и отдаются они прямо из буфера. При
    // раскладке подряд как в файле лежат только заголовок и паттерны.
    const uint32_t image_len = s_lay.image_len(s_rx.len);
    if (current) s_dev.set_module_image(accepted ? image : nullptr, accepted ? image_len : 0u);
    if (accepted) {
        ++s_stats.module_loads;
        // Принятый модуль на карте не играет до #31 или #65: движок не
        // собирается. Конец задаёт плеер GS.
        player::state::stage_loaded_track();
        s_parse.module_started = false;
    } else {
        ++s_stats.module_fails;
        if (short_module) ++s_stats.fails_short;
    }
    // Брошенному итогу хватает строки "dropped": "accepted" следом ей бы
    // противоречила.
    if (current) log_module_result(good, load, teardown_ms);
    log_module_details(parse_ms, good);
    // Удержание разбора снимается только здесь: плеер всё это время ждал,
    // отпустить раньше - сказать, что готово, когда не готово.
    release_parse_hold();
}

// Принят файл .mid: разобрать и отдать автомату таблицы. Плеер сразу
// после этого шлёт пробу #02, поэтому до конца разбора он придержан битом
// команды - его отпускает hold_parse_done.
SOUNDSINTH_NOINLINE void finish_midi() {
    const Received rx = drain_received();
    s_parse.midi_len  = s_rx.len;
    // Приём закончен: без этого bridge_poll звал бы пустой drain_ring на
    // каждом обороте всю песню. Счёт приёма .mid в журнал не идёт.
    s_stats.module_started = false;
    // Приём обязан быть целым, как у модуля: переполнение, потеря в кольце
    // или пустой поток - отказ. Файл длиннее kMidiWorkAt лёг бы под рабочую
    // область расписания, и её очистка стёрла бы его хвост. Нулевая длина
    // в begin() гасит прежний файл.
    const bool intact     = !s_rx.overflow && rx.lost == 0 && s_parse.midi_len != 0 && s_parse.midi_len <= kMidiWorkAt;
    uint8_t* const buffer = gs_buffer();
    if (!intact) {
        debug_logf("gs: midi stream damaged - %" PRIu32 " B, overflow %u, lost %" PRIu32 "\n", s_parse.midi_len, s_rx.overflow ? 1u : 0u, rx.lost);
    }
    // Разбор и подсчёт длины - проходы по файлу в PSRAM без обслуживания шины.
    const uint32_t begin_us = platform::mono_us();
    const bool parsed       = s_midi.begin(buffer, intact ? s_parse.midi_len : 0u, s_dev.midi_facts(), buffer + kMidiWorkAt, s_dev.midi_state_buffer());
    // Сброс или новый поток за время разбора - таблицы не ставятся.
    const uint32_t parse_us = platform::mono_us() - begin_us;
    const bool ok           = parsed && rx.current();
    if (ok) {
        s_dev.set_midi_tables(s_midi.names(), s_midi.info());
        s_dev.set_midi_tracks(s_midi.track_flags(), s_midi.track_count());
        // Врозь: frame() показывает на порцию, собранную next_frame(), а
        // порядок вычисления аргументов одного вызова не задан.
        const uint16_t n = s_midi.next_frame();
        s_dev.set_midi_frame(s_midi.frame(), n);
    }
    // Звучит только живой MIDI с порта A AY, а он берёт сэмплы из банка во
    // флеше. Без банка проба #02 получает "не готов", и плеер от MIDI
    // отказывается.
    const bool live_on = player::state::g_flash_bank.valid();
    if (ok && !live_on) debug_log("gs: midi not offered - no bank in flash, nothing would sound\n");
    // Буфер держит файл .mid, а не модуль: резиденту паттернов
    // отсюда не отдавать.
    s_dev.set_module_image(nullptr, 0);
    s_dev.set_midi_ready(ok && live_on);
    const devices::gs::MidiFileFacts& f = s_dev.midi_facts();
    debug_logf("gs: midi %s - %" PRIu32 " B, ppqn %u, tracks %u of %u, first at %u | len field %u, skipped %" PRIu32 ", stop at %" PRIu32 ", frame %" PRIu32
               " B, parse %" PRIu32 " us\n",
               ok ? "accepted" : (parsed ? "dropped by reset" : "REJECTED"), s_parse.midi_len, static_cast<unsigned>(f.division),
               static_cast<unsigned>(s_midi.track_count()), static_cast<unsigned>(f.track_count), static_cast<unsigned>(f.first_track),
               static_cast<unsigned>(f.file_length), s_midi.skipped(), s_midi.stopped_at(), s_midi.bytes_out(), parse_us);
    release_parse_hold();
}

} // namespace machine::gs::bridge
