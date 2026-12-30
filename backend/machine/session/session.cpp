// SPDX-License-Identifier: MIT
// Цикл сеанса на Core1: сессии хоста, обслуживание шины и карты, позиция,
// шаг плеера.

#include "machine/session/session.h"

#include <cinttypes>
#include <new> // размещающий new источника сессии

#include "platform/boot_mode.h"
#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "platform/usb_host.h"
#include "util/service.h"

#include "core/sample_rate.h"

#include "devices/bdi/bdi.h" // bdi_poll
#include "devices/sd/card_protocol.h"
#include "devices/sd/spi_emu.h"
#include "devices/storage/storage.h"
#include "devices/zcontroller/zcontroller.h"

#include "player/live/live_session.h"
#include "player/status.h"

#include "machine/core1_diag.h"
#include "machine/events.h"
#include "machine/gs/gs_bridge.h"
#include "machine/hal/host_link.h"
#include "machine/nav/nav_board.h" // nav_poll
#include "machine/protocol/track_meta.h"
#include "machine/session/session_internal.h"
#include "machine/session/session_watch.h"

namespace machine {

namespace {

using soundsinth::kSampleRateHz;
constexpr uint32_t kPositionIntervalUs = 1000000; // раз в секунду, для MM:SS достаточно
// Шаг перемотки за нажатие.
constexpr uint32_t kSeekStepFrames = 10u * kSampleRateHz;
// Столько без чтения порта состояния - хост ушёл из плеера. Клиент читает
// его в цикле без пауз; 200 мс - с запасом на кадр экрана и загрузку файла
// хостом.
constexpr uint32_t kHostGoneUs = 200000;
// Нагрузка - чаще позиции, окно усреднения 400 мс. Кадр телеметрии
// перезаписывается последним значением; под нагрузкой период растягивает цикл.
constexpr uint32_t kEngineLoadIntervalUs = 400000;

// Целый корень с округлением вверх, перебором: до sqrt(v) итераций.
constexpr uint32_t sqrt_ceil(uint32_t v) {
    uint32_t r = 0;
    while ((r + 1u) * (r + 1u) <= v) {
        ++r;
    }
    return r * r < v ? r + 1u : r;
}
static_assert(sqrt_ceil(0) == 0 && sqrt_ceil(1) == 1 && sqrt_ceil(2) == 2 && sqrt_ceil(16) == 4 && sqrt_ceil(17) == 5, "rounds up");

uint8_t clamp_u8(uint32_t v, uint32_t hi) {
    return static_cast<uint8_t>(v > hi ? hi : v);
}

// Сон холостого витка: будит любое прерывание связи (порт, заказ сектора,
// байт протокола, GS) или срок - флаги другого ядра (позиция, конец трека)
// ждут не дольше.
constexpr uint32_t kSleepMaxUs = 1000;
// Сон ожидания данных от хоста (serve_and_wait): чтение статуса хостом
// прерывания не даёт, и без предела ядро после разобранной команды спало бы
// до чужого прерывания, а хост, не видя запроса, уходил бы в HALT на кадр.
constexpr uint32_t kServeSleepMaxUs = 100;

// Байт громкости хоста цепочка звука разбирает своими масками.
static_assert(protocol::kVolumeStepMask == player::kUserVolumeStepMask && protocol::kVolumeAutoBit == player::kUserVolumeAutoBit,
              "the volume byte of the host is what the audio chain decodes");

// VU и спектр, посчитанные другим ядром, - в кадры телеметрии; уходят те, что
// изменились и заказаны хостом.
void publish_meters(SessionOrchestrator& orch) {
    const uint32_t vu = player::telemetry().vu.load(std::memory_order_relaxed);
    orch.protocol.set_vu(static_cast<uint8_t>(vu), static_cast<uint8_t>(vu >> 8));
    uint8_t bands[player::kSpectrumWords * 4u];
    for (uint32_t w = 0; w < player::kSpectrumWords; ++w) {
        const uint32_t v = player::telemetry().spectrum[w].load(std::memory_order_relaxed);
        for (uint32_t b = 0; b < 4; ++b) {
            bands[4 * w + b] = static_cast<uint8_t>(v >> (8 * b));
        }
    }
    orch.protocol.set_spectrum(bands);
}

// Полоса загрузки потока хосту (VGM - файл, MP3 - кольцо). Не встраивается:
// send_position_if_due встроена в цикл и serve_and_wait в SRAM, а полосе
// нужны переменные на стеке.
SOUNDSINTH_NOINLINE void publish_stream_progress(SessionOrchestrator& orch) {
    uint16_t all = 0, left = 0, done = 0;
    if (player::track_stream_progress(all, left, done)) orch.protocol.set_psram_stats(all, left, done);
}

// Позиция хосту раз в секунду. Зовётся и из цикла сеанса, и из ожидания
// данных на шаге догрузки: сэмпл грузится окнами подряд, иногда секундами,
// без этого часы хоста перескакивают секунду.
void send_position_if_due(SessionOrchestrator& orch, uint32_t now) {
    if (now - orch.last_position_us < kPositionIntervalUs) return;
    publish_stream_progress(orch);
    const MinSec t = to_min_sec(player::playback().playback_frames.load(std::memory_order_relaxed));
    // Перемотка вперёд есть у всего, что играет из файла; у живого MIDI её
    // нет - строки приходят из потока, отматывать нечего.
    const bool seekable = !player::live::session_active();
    uint8_t flags       = seekable ? protocol::kStateSeekable : 0u;
    if (player::playback().playback_paused.load(std::memory_order_relaxed)) flags |= protocol::kStatePaused;
    if (player::playback().auto_volume_on.load(std::memory_order_relaxed)) flags |= protocol::kStateAutoVol;
    if (player::playback().stream_starved.load(std::memory_order_relaxed)) flags |= protocol::kStateStarved;
    orch.protocol.set_position(t.minutes, t.seconds, protocol::PlaybackState::Playing, flags);
    // Чипы и приёмы, найденные по ходу игры, - хосту досылкой метаданных.
    protocol::refresh_track_meta(orch.protocol);
    orch.last_position_us = now;
}

// VU и спектр хосту, как только Core0 их обновил: свой таймер добавил бы до
// шага задержки. Зовётся и из цикла сеанса, и из ожидания данных: догрузка
// сэмпла идёт окнами подряд, иногда секундами. В SRAM: проверка идёт на
// каждом обороте цикла Core1.
void SOUNDSINTH_HOT_PATH(send_meters_if_updated)(SessionOrchestrator& orch) {
    const uint32_t seq = player::telemetry().meter_seq.load(std::memory_order_acquire);
    if (seq == orch.meter_seq || !player::telemetry().meter_wanted.load(std::memory_order_relaxed)) return;
    orch.meter_seq = seq;
    publish_meters(orch);
}

// Арбитр носителя пропускает хост вперёд фоновых чтений (банк .mid):
// заказы хоста забирает эмулятор карты.
void SOUNDSINTH_HOT_PATH(yield_storage_to_host)(void*) {
    devices::sd::sd_spi_task();
}

// Обслуживание из ожиданий драйвера карты: только шина. Эмулятор карты
// отсюда не двигается - он сам пошёл бы к карте, которая занята тем самым
// ожиданием, и получил бы отказ.
void SOUNDSINTH_HOT_PATH(serve_bus_while_card_waits)(void*) {
    count_core1_loop();
    hal::host_service();
}

// Ожидания внутри USB-стека - обмен с флешкой, при отказе устройства до
// 2 с: к шине добавляется цикл эмулятора карты. Без него заказ сектора от
// машины в это время не берёт никто, и esxDOS, прождав токен сорок тысяч
// опросов, срывается.
//
// Только для USB. Ожиданию самой карты этого давать нельзя: цикл
// эмулятора сам ходит к носителю, и вышла бы рекурсия в драйвер карты.
// В обратную сторону всё закрыто признаком внутри sd_spi_task: ожидание
// обмена с флешкой приходит сюда изнутри этого же цикла.
void SOUNDSINTH_HOT_PATH(serve_bus_and_card_while_usb_waits)(void* user) {
    serve_bus_while_card_waits(user);
    devices::sd::sd_spi_task();
}

void SOUNDSINTH_HOT_PATH(on_session_start)(void* user, uint32_t, uint32_t file_length, uint8_t telemetry, uint8_t load_order) {
    auto* self                = static_cast<SessionOrchestrator*>(user);
    self->pending_file_length = file_length;
    self->pending_gone_seen   = g_host_gone.load(std::memory_order_relaxed);
    self->telemetry           = telemetry;
    // Всё, кроме ByPlayback, - ByFile: хост без выбора стратегии шлёт ноль.
    self->pending_load_order =
        (load_order == static_cast<uint8_t>(player::load::LoadOrder::ByPlayback)) ? player::load::LoadOrder::ByPlayback : player::load::LoadOrder::ByFile;
    self->session_pending = true;
}

void SOUNDSINTH_HOT_PATH(on_reset)(void* user) {
    auto* self          = static_cast<SessionOrchestrator*>(user);
    self->reset_by_host = true;
    // START и RESET в одном разборе: сессию, от которой хост ушёл, не
    // начинать. START после RESET взведёт её снова - колбэки идут по порядку
    // кадров.
    self->session_pending = false;
    if (self->current_bus_source != nullptr) self->current_bus_source->on_reset();
    // Хост от трека ушёл: загрузка встаёт, звук гаснет, даже без следующей
    // сессии (ESC тоже глушит звук).
    player::track_abort();
}

// Музыка без хоста остановлена (сброс машины, запуск программы или F10): трек и его
// догрузка закрыты, собранный, но не начатый - не собирается, движок с
// живым MIDI сносит Core0. Карта GS сброшена, если просили.
SOUNDSINTH_NOINLINE void stop_music(bool gs_reset) {
    // F10 под живым MIDI ничего не делает: поток идёт с машины, и снос
    // движка только сбросил бы программы до конца пьесы. F10 - чтобы
    // выключить музыку платы после сброса при STOP_MUSIC_ON_RESET=0.
    if (!gs_reset && player::live::session_active()) {
        debug_log("session: F10 ignored - live MIDI is playing\n");
        return;
    }
    const char* const why = !gs_reset ? "F10" : (g_stop_by_program.load(std::memory_order_relaxed) ? "a program start" : "the machine reset");
    debug_logf("session: music stopped by %s, playing %u, t=%" PRIu32 " ms\n", why, player::track_playing() ? 1u : 0u, platform::mono_ms());
    player::track_close();
    if (gs_reset) {
        gs::bridge_machine_reset();
    } else {
        gs::bridge_stop_effects();
    }
    player::forget_built_track();
}

// Средняя полифония и загрузка ядра за период опроса. Счётчики нагрузки
// монотонные: сбрасывать их с этого ядра - гонка. Прошлые
// значения хранятся здесь, считается разность.
struct EngineLoadWatch {
    uint32_t last_us;
    uint32_t busy_us;
    uint32_t voice_ticks;
    uint32_t voice_sq;
};

EngineLoadWatch engine_load_watch_now(uint32_t now) {
    return {now, player::telemetry().render_busy_us.load(std::memory_order_relaxed), player::telemetry().voice_count_ticks.load(std::memory_order_relaxed),
            player::telemetry().voice_count_sq_sum.load(std::memory_order_relaxed)};
}

// Раз в kEngineLoadIntervalUs: во флеше, расчёт с делениями кадру цикла не нужен.
SOUNDSINTH_NOINLINE void report_engine_load(SessionOrchestrator& orch, EngineLoadWatch& w, uint32_t now) {
    const EngineLoadWatch cur = engine_load_watch_now(now);
    // Пик читается со сбросом: максимум за период монотонным числом не
    // выразить.
    const uint32_t vpeak = player::take_voice_count_peak();

    const uint32_t d_busy  = cur.busy_us - w.busy_us; // разность переживает переполнение uint32
    const uint32_t d_wall  = now - w.last_us;
    const uint32_t d_ticks = cur.voice_ticks - w.voice_ticks;
    const uint32_t d_sq    = cur.voice_sq - w.voice_sq;

    uint32_t cpu = (d_wall > 0) ? (d_busy * 100u) / d_wall : 0u;
    if (cpu > 100u) cpu = 100u; // округление на границе

    // Квадратичное среднее с округлением вверх: хватит ли ядра, решает
    // всплеск, а обычное среднее его почти не замечает. Корень целочисленный,
    // перебором: до SOUNDSINTH_MAX_VOICES итераций за период.
    const uint32_t mean_sq = (d_ticks > 0) ? (d_sq / d_ticks) : 0u;
    const uint32_t typical = sqrt_ceil(mean_sq);

    // Уровень сброса голосов считает Core0 (видит бюджет), здесь только
    // пересылка.
    const uint32_t cull = player::telemetry().voice_cull_level.load(std::memory_order_relaxed);
    orch.protocol.set_engine_load(clamp_u8(typical, 255u), clamp_u8(vpeak, 255u), static_cast<uint8_t>(cpu), clamp_u8(cull, player::kVoiceCullLevelMax));
    w = cur;
}

// На витке - только проверка срока.
SOUNDSINTH_ALWAYS_INLINE void update_engine_load(SessionOrchestrator& orch, EngineLoadWatch& w, uint32_t now) {
    if (now - w.last_us >= kEngineLoadIntervalUs) report_engine_load(orch, w, now);
}

// Громкость платы - в кадр сброса: с неё хост начинает.
void publish_volume(SessionOrchestrator& orch) {
    const uint8_t v = player::playback().user_volume.load(std::memory_order_relaxed);
    orch.protocol.set_volume(static_cast<uint8_t>(protocol::kVolumeOp | (v & (protocol::kVolumeStepMask | protocol::kVolumeAutoBit))));
}

// Управление от хоста по нажатию: громкость v (0 - не трогали) и op. Во
// флеше - зовётся только на нажатиях.
SOUNDSINTH_NOINLINE void apply_transport(SessionOrchestrator& orch, uint8_t v, protocol::TransportOp op) {
    if (v != 0) {
        player::set_user_volume(v);
        publish_volume(orch);
        debug_logf("transport: volume step %u, auto %s\n", v & protocol::kVolumeStepMask, (v & protocol::kVolumeAutoBit) != 0 ? "on" : "off");
    }
    switch (op) {
        case protocol::TransportOp::PauseToggle: {
            const bool on = !player::playback().playback_paused.load(std::memory_order_relaxed);
            player::set_paused(on);
            debug_logf("transport: pause %s\n", on ? "on" : "off");
            break;
        }
        case protocol::TransportOp::SeekForward:
            // Копится: нажали дважды - уехали вдвое дальше. Исполняет
            // Core0, когда выход погаснет.
            if (player::track_playing()) {
                player::seek_forward(kSeekStepFrames);
            }
            break;
        // Назад движок не умеет: секвенсор к нулю не возвращается.
        default:
            break;
    }
}

// Прерывание управление только накопило. Ворота встроены в виток: опрос
// идёт на каждом проходе, разбор - во флеше.
SOUNDSINTH_ALWAYS_INLINE void serve_transport(SessionOrchestrator& orch) {
    const uint8_t v                = orch.protocol.take_volume_request();
    const protocol::TransportOp op = orch.protocol.take_transport_request();
    if (v != 0 || op != protocol::TransportOp::None) apply_transport(orch, v, op);
}

ConfigModeServe s_config_mode = nullptr;

void serve_configurator(SessionOrchestrator& orch) {
    uint8_t* const page = platform::config_rom_page();
    if (page != nullptr && s_config_mode != nullptr) s_config_mode(orch.protocol, page);
}

} // namespace

void SOUNDSINTH_HOT_PATH(serve_and_wait)(void* user) {
    count_core1_loop();
    devices::sd::sd_spi_task();
    hal::host_service();
    hal::idle_wait(kServeSleepMaxUs);
    watch_core0(platform::mono_us());
    platform::usb_host_task_in_wait();
    devices::zcontroller::zcontroller_tick();
    auto& orch = *static_cast<SessionOrchestrator*>(user);
    send_meters_if_updated(orch);
    if (!orch.background_load) return;
    // После START хосту уходит Loading нового трека, а не Playing прошлого.
    if (!orch.session_pending) send_position_if_due(orch, platform::mono_us());
    // Хост ушёл в навигатор посреди чтения окна: данных нет, пока он не
    // вернётся, а навигатору и дисководам ответ нужен сейчас.
    devices::bdi::bdi_poll();
    nav::nav_poll();
}

void session_set_config_mode(ConfigModeServe serve) {
    s_config_mode = serve;
}

void SOUNDSINTH_HOT_PATH(serve_without_wait)(void*) {
    count_core1_loop();
    devices::sd::sd_spi_task();
    hal::host_service();
}

protocol::HostProtocol::Callbacks session_orchestrator_callbacks(SessionOrchestrator& orch) {
    protocol::HostProtocol::Callbacks cb;
    cb.user             = &orch;
    cb.on_session_start = &on_session_start;
    cb.on_reset         = &on_reset;
    return cb;
}

// Шина и протокол целиком на Core1: обработчики шины и этот цикл на одном
// ядре, гонок по HostProtocol нет (он не потокобезопасен). По времени этот
// цикл не критичен: защёлкивающая часть обмена сделана в ISR и PIO.
namespace {

// Память трека просят плеер GS (#30) и живой режим: план и фоновая
// догрузка прошлого трека закрываются до передачи. Встроено в виток.
SOUNDSINTH_ALWAYS_INLINE void hand_over_track_memory() {
    // Плеер GS начал загрузку модуля: план и фоновая догрузка прошлого
    // трека закрываются, иначе они вытесняли бы и грузили по чужому плану
    // поверх модуля.
    if ((player::track_playing() || player::track_has_plan()) && gs::bridge_track_memory_requested()) {
        player::track_drop("the GS player (#30)");
    }
    // Живой режим просит память трека, в которую пишет фоновая догрузка: сеанс
    // закрыть до разрешения, иначе список свободных страниц пересоберут посреди записи.
    if (player::live::track_memory_requested()) {
        if (player::track_playing()) player::track_drop("live MIDI");
        gs::bridge_track_memory_taken();
        player::live::track_memory_grant();
    }
    // Живой режим снял файловый трек: Ended сразу, пока кадры сравнимы с длиной
    // файла. После выхода g_playback_frames - от живого движка, конец не наступит
    // или придёт с чужим временем.
    if (player::track_playing() && player::live::session_active()) player::track_taken_by_live();
}

// Трек играет: конец (Ended один раз шлёт плеер через клиента) или позиция
// хосту, нагрузка и индикаторы. Встроено в виток.
SOUNDSINTH_ALWAYS_INLINE void serve_track_end(SessionOrchestrator& orch, EngineLoadWatch& load_watch, uint32_t now) {
    if (!player::track_poll_end()) send_position_if_due(orch, now);
    update_engine_load(orch, load_watch, now);
    send_meters_if_updated(orch);
}

// --- Клиент трека: ответы хосту по ходу загрузки и игры ---

void track_meta(void* user, const player::TrackMeta& m) {
    auto& orch = *static_cast<SessionOrchestrator*>(user);
    if (m.file_info) protocol::publish_file_info(m.total_frames, *m.file_song);
    protocol::publish_track_meta(orch.protocol, m.format, m.song, m.vgm, m.mp3, m.chiptune);
}

void track_progress(void* user, uint16_t all, uint16_t left, uint16_t done) {
    static_cast<SessionOrchestrator*>(user)->protocol.set_psram_stats(all, left, done);
}

void track_plan_done(void* user) {
    auto& orch = *static_cast<SessionOrchestrator*>(user);
    log_session_link(orch.protocol.session_counters(), "planned set loaded");
    orch.link_reported = true;
}

void track_failure_report(void* user) {
    log_failure_counters(static_cast<SessionOrchestrator*>(user)->protocol.session_counters());
}

uint32_t track_source_misses(void* user) {
    const auto& orch = *static_cast<SessionOrchestrator*>(user);
    return orch.current_bus_source != nullptr ? orch.current_bus_source->window_missed() : 0u;
}

void track_ended(void* user, uint32_t played) {
    const MinSec t = to_min_sec(played);
    static_cast<SessionOrchestrator*>(user)->protocol.set_position(t.minutes, t.seconds, protocol::PlaybackState::Ended);
}

} // namespace

// Раз на трек и сама зовёт только флеш: во флеше, а не встроенной в цикл
// Core1. Кадр снят до загрузки: track_load цикл зовёт сам.
SOUNDSINTH_NOINLINE void prepare_session(SessionOrchestrator& orch) {
    // Метаданные прошлого трека читают его файл: до загрузки нового - снять.
    orch.protocol.set_track_meta(nullptr, nullptr);
    orch.session_pending = false;
    orch.reset_by_host   = false;
    player::set_meter_wanted((orch.telemetry & (protocol::HostProtocol::kTelemetryVu | protocol::HostProtocol::kTelemetrySpectrum)) != 0);
    // Итог связи прошлой сессии, если она кончилась раньше конца плана или шла без плана.
    if (!orch.link_reported) {
        log_session_link(orch.protocol.previous_session_counters(), "previous session");
    }
    orch.link_reported = false;

    if (orch.current_bus_source != nullptr) {
        orch.current_bus_source->~BusByteSource();
        orch.current_bus_source = nullptr;
    }
    // Сброс от хоста уже попросил снести движок, но Core0 делает это не
    // мгновенно: загрузка ждёт сноса, пока шина обслуживается.
    g_core1_phase.store(Core1Phase::TeardownWait, std::memory_order_relaxed);
    orch.teardown_wait_ms = player::track_begin(&serve_and_wait, &orch);
    g_core1_phase.store(Core1Phase::Load, std::memory_order_relaxed);
    // Трек через протокол платы - плееру GS мегабайт больше не нужен.
    gs::bridge_release_buffer();
    orch.current_bus_source =
        new (orch.bus_source_storage) protocol::BusByteSource(orch.protocol, orch.pending_file_length, &serve_and_wait, &orch, orch.pending_gone_seen);
    // Сброс, пришедший, пока плеер ждал сноса, источника ещё не застал: без
    // этого фаза A ждала бы окна от ушедшего хоста до следующего сброса.
    if (orch.reset_by_host) orch.current_bus_source->on_reset();

    player::TrackRequest& r = orch.request;
    r.src                   = orch.current_bus_source->as_byte_source();
    r.length                = orch.pending_file_length;
    r.order                 = orch.pending_load_order;
    const auto pick         = orch.protocol.session_song();
    r.song                  = pick.song;
    r.song_seconds          = pick.seconds;
    r.song_fade             = pick.fade;
    r.src_aborted           = orch.current_bus_source->aborted_flag();
    r.wait                  = &serve_and_wait;
    r.wait_user             = &orch;
    r.client.user           = &orch;
    r.client.meta           = &track_meta;
    r.client.progress       = &track_progress;
    r.client.plan_done      = &track_plan_done;
    r.client.failure_report = &track_failure_report;
    r.client.source_misses  = &track_source_misses;
    r.client.ended          = &track_ended;
}

SOUNDSINTH_NOINLINE bool finish_session(SessionOrchestrator& orch, player::LoadOutcome outcome) {
    switch (outcome) {
        case player::LoadOutcome::Playing:
            orch.protocol.mark_session_ready();
            return true;
        case player::LoadOutcome::Failed:
            // Об отказе хосту говорит состояние Failed в кадре позиции,
            // причина - только в журнале.
            orch.link_reported = true;
            orch.protocol.end_session();
            // После end_session(): он сбрасывает несданную телеметрию.
            orch.protocol.set_position(0, 0, protocol::PlaybackState::Failed);
            return false;
        default:
            // Прервано сбросом: после RESET хоста протокол уже сброшен; после
            // сброса машины его сбросит RESET следующей программы хоста.
            return false;
    }
}

namespace {

// Службы ожидания и выпуск машины из сброса - раз за работу платы, во флеше.
SOUNDSINTH_NOINLINE void session_prologue(SessionOrchestrator& orch) {
    publish_volume(orch);
    // Флеш-банк читает живой MIDI: сэмпл - до 16.8 мс одним чтением, без
    // обслуживания заказы карты и шина всё это время ждут.
    player::set_bank_service(&serve_without_wait);
    devices::storage::storage_set_host_yield(&yield_storage_to_host, nullptr);
    // Долгая работа ядра: проход длительности держит виток Core1 секундами,
    // перекодировка сэмпла - до 4.5 с, и заказ сектора от esxDOS ждёт всё это
    // время.
    util::set_long_work_service(&serve_without_wait, nullptr);
    devices::sd::sd_card_set_wait_service(&serve_bus_while_card_waits, nullptr);
    // То же для флешки: её сектор идёт миллисекунды, и всё это время машина
    // ждёт ответа на шине.
    //
    // Стек USB поднимается всегда, значит и обслуживать его надо всегда:
    // виток берёт критическую секцию и гасит на этом ядре все прерывания,
    // в том числе шинные, и без обслуживания машина встаёт.
    platform::usb_host_set_wait_service(&serve_bus_and_card_while_usb_waits, nullptr);

    debug_log("session_orchestrator_run: entering event loop\n");

    hal::host_release_reset();
    debug_log("session_orchestrator_run: host reset released\n");
}

} // namespace

void SOUNDSINTH_HOT_PATH(session_orchestrator_run)(SessionOrchestrator& orch) {
    session_prologue(orch);
    orch.last_position_us = platform::mono_us();
    // Прошлые значения монотонных счётчиков нагрузки: период усреднения
    // задаёт этот цикл.
    EngineLoadWatch load_watch = engine_load_watch_now(orch.last_position_us);
    uint32_t stops_seen        = g_music_stop_req.load(std::memory_order_relaxed);
    uint32_t gs_resets_seen    = g_gs_reset_req.load(std::memory_order_relaxed);
    uint32_t host_gone_seen    = g_host_gone.load(std::memory_order_relaxed);
    for (;;) {
        if (const uint32_t r = g_host_gone.load(std::memory_order_relaxed); r != host_gone_seen) {
            host_gone_seen = r;
            orch.protocol.drop_partial_command();
        }
        if (const uint32_t r = g_music_stop_req.load(std::memory_order_acquire); r != stops_seen) {
            stops_seen       = r;
            const uint32_t g = g_gs_reset_req.load(std::memory_order_relaxed);
            stop_music(g != gs_resets_seen);
            gs_resets_seen = g;
        }
        hand_over_track_memory();
        // Эмуляция GS: разобрать накопленный модуль. Здесь, а не в прерывании:
        // снос прежнего движка - десятки миллисекунд, разбор - единицы.
        count_core1_loop();
        g_core1_phase.store(Core1Phase::Loop, std::memory_order_relaxed);
        mark_core1_step(Core1Step::GsPoll);
        gs::bridge_poll();
        const uint32_t now = platform::mono_us();
        mark_core1_step(Core1Step::Watch);
        watch_core0(now);
        watch_playback(now);
        mark_core1_step(Core1Step::HostService);
        hal::host_service();
        // Пока не вызвано, хост на чтении сектора ждёт, поэтому - в самом частом
        // месте цикла. Во всех сборках: карту читает и DivMMC.
        mark_core1_step(Core1Step::SdTask);
        devices::sd::sd_spi_task();
        // Виток USB-хоста: другого планировщика на этом ядре нет. Стек
        // разбирает уже принятое и возвращается; на ПК это пустышка.
        mark_core1_step(Core1Step::UsbTask);
        platform::usb_host_task();
        // После витка USB: флешка встаёт в нём, и порт 0x77 узнаёт о ней
        // тем же витком.
        devices::zcontroller::zcontroller_tick();
        serve_transport(orch);
        // Конфигуратор настроек: правка значений и выход.
        serve_configurator(orch);
        // Beta Disk: цилиндры образов с карты и запись в них. Здесь, а не в
        // ожиданиях носителя: карту отсюда можно читать без рекурсии.
        devices::bdi::bdi_poll();
        nav::nav_poll();

        if (player::track_playing() && !orch.session_pending) serve_track_end(orch, load_watch, now);

        if (!orch.session_pending) {
            // Фоновая догрузка - шаг за проход цикла: между шагами шина
            // обслуживается, next/prev/ESC работают. Сэмплы файла, журнал VGM и
            // кольцо MP3 идут от хоста - только пока он в плеере; сэмплы .mid -
            // из банка на карте, без хоста. Модулю чипа догружать нечего.
            const bool from_host = player::track_needs_source();
            const bool host_here = platform::mono_us() - hal::host_last_seen_us() < kHostGoneUs;
            if (player::track_playing() && from_host && host_here != orch.host_here) {
                orch.host_here = host_here;
                log_host_presence(host_here);
            }
            // Живая подгрузка - перед плановой: её ждёт нота, которая уже
            // выписана в строку, а план грузит впрок.
            mark_core1_step(Core1Step::LiveServe);
            bool loaded = player::live::serve_requests();
            if (!loaded && player::track_playing() && (host_here || !from_host)) {
                mark_core1_step(Core1Step::PlanLoad);
                orch.background_load = true;
                loaded               = player::track_step();
                orch.background_load = false;
            }
            mark_core1_step(Core1Step::IdleWait);
            if (!loaded) hal::idle_wait(kSleepMaxUs);
            continue;
        }
        // Новая сессия: состояние прошлого трека снимает плеер (track_begin),
        // g_song_ended и g_playback_finished - track_load_begin.
        mark_core1_step(Core1Step::RunSession);
        prepare_session(orch);
        if (finish_session(orch, player::track_load(orch.request, orch.teardown_wait_ms))) orch.last_position_us = platform::mono_us();
    }
}

} // namespace machine