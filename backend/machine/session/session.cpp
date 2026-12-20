// SPDX-License-Identifier: MIT
// Цикл сеанса на Core1: сессии хоста, обслуживание шины и карты, позиция,
// фоновая догрузка.

#include "machine/session/session.h"

#include <cinttypes>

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
#include "player/state/playback.h"
#include "player/state/telemetry.h"
#include "player/state/track.h"

#include "machine/core1_diag.h"
#include "machine/events.h"
#include "machine/gs/gs_bridge.h"
#include "machine/hal/host_link.h"
#include "machine/nav/nav_board.h" // nav_poll
#include "machine/protocol/track_meta.h"
#include "machine/session/session_internal.h"
#include "machine/session/session_watch.h"
#include "machine/session/stream_load.h"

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

constexpr uint16_t kEvictLogStep = 64;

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

// Загрузка сэмпла idx из источника сессии - для progressive_load_next.
bool load_planned_sample(void* user, uint16_t idx, const char** reason_out) {
    auto& orch = *static_cast<SessionOrchestrator*>(user);
    // Флаг только для диагностики: попадают ли заминки ровно в окно
    // загрузки. Вокруг самой загрузки: шаг Waiting (при тесной памяти у .mid
    // - на каждом проходе цикла) ничего не грузит.
    player::state::set_background_loading(true);
    const bool ok = player::load::load_track_sample(orch.track.load_result.format, orch.current_bus_source->as_byte_source(), player::state::g_track_memory,
                                                    player::state::g_song, idx, reason_out);
    player::state::set_background_loading(false);
    return ok;
}

// Сон холостого витка: будит любое прерывание связи (порт, заказ сектора,
// байт протокола, GS) или срок - флаги другого ядра (позиция, конец трека)
// ждут не дольше.
constexpr uint32_t kSleepMaxUs = 1000;
// Сон ожидания данных от хоста (serve_and_wait): чтение статуса хостом
// прерывания не даёт, и без предела ядро после разобранной команды спало бы
// до чужого прерывания, а хост, не видя запроса, уходил бы в HALT на кадр.
constexpr uint32_t kServeSleepMaxUs = 100;

// Шаг повторного прохода по плану - не чаще: 4 записи плана за шаг, план
// до 810 записей - полный круг около 4 с, а упреждение у .mid 10 с.
constexpr uint32_t kRescanIntervalUs = 20000;

// Байт громкости хоста цепочка звука разбирает своими масками.
static_assert(protocol::kVolumeStepMask == player::state::kUserVolumeStepMask && protocol::kVolumeAutoBit == player::state::kUserVolumeAutoBit,
              "the volume byte of the host is what the audio chain decodes");

// VU и спектр, посчитанные другим ядром, - в кадры телеметрии; уходят те, что
// изменились и заказаны хостом.
void publish_meters(SessionOrchestrator& orch) {
    const uint32_t vu = player::state::g_vu.load(std::memory_order_relaxed);
    orch.protocol.set_vu(static_cast<uint8_t>(vu), static_cast<uint8_t>(vu >> 8));
    uint8_t bands[player::state::kSpectrumWords * 4u];
    for (uint32_t w = 0; w < player::state::kSpectrumWords; ++w) {
        const uint32_t v = player::state::g_spectrum[w].load(std::memory_order_relaxed);
        for (uint32_t b = 0; b < 4; ++b) {
            bands[4 * w + b] = static_cast<uint8_t>(v >> (8 * b));
        }
    }
    orch.protocol.set_spectrum(bands);
}

// Позиция хосту раз в секунду. Зовётся и из цикла сеанса, и из ожидания
// данных на шаге догрузки: сэмпл грузится окнами подряд, иногда секундами,
// без этого часы хоста перескакивают секунду.
void send_position_if_due(SessionOrchestrator& orch, uint32_t now) {
    if (now - orch.last_position_us < kPositionIntervalUs) return;
    if (orch.track.needs_feed()) publish_stream_buffer(orch);
    const MinSec t = to_min_sec(player::state::g_playback_frames.load(std::memory_order_relaxed));
    // Перемотка вперёд есть у всего, что играет из файла; у живого MIDI её
    // нет - строки приходят из потока, отматывать нечего.
    const bool seekable = !player::live::session_active();
    uint8_t flags       = seekable ? protocol::kStateSeekable : 0u;
    if (player::state::g_playback_paused.load(std::memory_order_relaxed)) flags |= protocol::kStatePaused;
    if (player::state::g_auto_volume_on.load(std::memory_order_relaxed)) flags |= protocol::kStateAutoVol;
    if (player::state::g_stream_starved.load(std::memory_order_relaxed)) flags |= protocol::kStateStarved;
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
    const uint32_t seq = player::state::g_meter_seq.load(std::memory_order_acquire);
    if (seq == orch.meter_seq || !player::state::g_meter_wanted.load(std::memory_order_relaxed)) return;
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
    self->telemetry           = telemetry;
    // Всё, кроме ByPlayback, - ByFile: хост без выбора стратегии шлёт ноль.
    self->pending_load_order =
        (load_order == static_cast<uint8_t>(player::load::LoadOrder::ByPlayback)) ? player::load::LoadOrder::ByPlayback : player::load::LoadOrder::ByFile;
    self->session_pending = true;
}

void SOUNDSINTH_HOT_PATH(on_reset)(void* user) {
    auto* self          = static_cast<SessionOrchestrator*>(user);
    self->reset_by_host = true;
    self->playing       = false;
    // START и RESET в одном разборе: сессию, от которой хост ушёл, не
    // начинать. START после RESET взведёт её снова - колбэки идут по порядку
    // кадров.
    self->session_pending = false;
    if (self->current_bus_source != nullptr) self->current_bus_source->on_reset();
    // Хост от трека ушёл. Безусловно, даже без следующей сессии (ESC тоже
    // глушит звук).
    player::state::forget_built_track();
}

// Трек платы снят плеером GS или живым MIDI: план и фоновая догрузка
// закрываются, хост о закрытии не узнаёт (Ended не уходит) - без строки это
// в журнале не отличить от залипания. who - кто снял.
SOUNDSINTH_NOINLINE void drop_track(SessionOrchestrator& orch, const char* who) {
    debug_logf("session: board track dropped by %s, loaded %u of %u, t=%" PRIu32 " ms\n", who, orch.track.plan.plan_next, orch.track.plan.plan_count,
               platform::mono_ms());
    close_session_source(orch);
    orch.playing = false;
}

// Музыка без хоста остановлена (сброс машины или F10): трек и его
// догрузка закрыты, собранный, но не начатый - не собирается, движок с
// живым MIDI сносит Core0. Карта GS сброшена, если просили.
SOUNDSINTH_NOINLINE void stop_music(SessionOrchestrator& orch, bool gs_reset) {
    // F10 под живым MIDI ничего не делает: поток идёт с машины, и снос
    // движка только сбросил бы программы до конца пьесы. F10 - чтобы
    // выключить музыку платы после сброса при STOP_MUSIC_ON_RESET=0.
    if (!gs_reset && player::live::session_active()) {
        debug_log("session: F10 ignored - live MIDI is playing\n");
        return;
    }
    debug_logf("session: music stopped by %s, playing %u, t=%" PRIu32 " ms\n", gs_reset ? "the machine reset" : "F10", orch.playing ? 1u : 0u,
               platform::mono_ms());
    close_session_source(orch);
    orch.playing = false;
    if (gs_reset) {
        gs::bridge_machine_reset();
    } else {
        gs::bridge_stop_effects();
    }
    player::state::forget_built_track();
}

// Конец трека: Ended хосту и строка журнала. Почему кончился - с числами.
// "Загрузился и сразу уехал на следующий" одинаково выглядит для двух
// причин: секвенсор объявил файл вырожденным, или длительность посчиталась
// нулём и played >= total сработало сразу.
SOUNDSINTH_NOINLINE void notify_ended(SessionOrchestrator& orch, uint32_t played, bool song_ended) {
    orch.track.ended_notified = true;
    const MinSec t            = to_min_sec(played);
    orch.protocol.set_position(t.minutes, t.seconds, protocol::PlaybackState::Ended);
    debug_logf("track ended: %s, played %" PRIu32 " s of %" PRIu32 " s, t=%" PRIu32 " ms\n", song_ended ? "sequencer declared the end" : "full duration played",
               played / kSampleRateHz, orch.track.load_result.total_frames / kSampleRateHz, platform::mono_ms());
    // Итог догрузки за трек: строка evict: идёт не на каждом вытеснении.
    const player::load::ProgressiveLoader& pl = orch.track.plan;
    if (pl.plan_count != 0) {
        debug_logf("plan: evicted %u, reloaded %u, rescan failed %u, failed %u, capped %u\n", pl.evicted, pl.reloaded, pl.rescan_failed, pl.plan_failed,
                   pl.evict_capped);
    }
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
    return {now, player::state::g_render_busy_us.load(std::memory_order_relaxed), player::state::g_voice_count_ticks.load(std::memory_order_relaxed),
            player::state::g_voice_count_sq_sum.load(std::memory_order_relaxed)};
}

void update_engine_load(SessionOrchestrator& orch, EngineLoadWatch& w, uint32_t now) {
    if (now - w.last_us < kEngineLoadIntervalUs) return;
    const EngineLoadWatch cur = engine_load_watch_now(now);
    // Пик читается со сбросом: максимум за период монотонным числом не
    // выразить.
    const uint32_t vpeak = player::state::take_voice_count_peak();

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
    const uint32_t cull = player::state::g_voice_cull_level.load(std::memory_order_relaxed);
    orch.protocol.set_engine_load(clamp_u8(typical, 255u), clamp_u8(vpeak, 255u), static_cast<uint8_t>(cpu), clamp_u8(cull, player::state::kVoiceCullLevelMax));
    w = cur;
}

// Управление от хоста: прерывание его только накопило. Встроено в виток:
// опрос идёт на каждом проходе.
SOUNDSINTH_ALWAYS_INLINE void serve_transport(SessionOrchestrator& orch) {
    if (const uint8_t v = orch.protocol.take_volume_request(); v != 0) {
        player::state::g_user_volume.store(v, std::memory_order_relaxed);
        debug_logf("transport: volume step %u, auto %s\n", v & protocol::kVolumeStepMask, (v & protocol::kVolumeAutoBit) != 0 ? "on" : "off");
    }
    switch (orch.protocol.take_transport_request()) {
        case protocol::TransportOp::PauseToggle: {
            const bool on = !player::state::g_playback_paused.load(std::memory_order_relaxed);
            player::state::set_playback_paused(on);
            debug_logf("transport: pause %s\n", on ? "on" : "off");
            break;
        }
        case protocol::TransportOp::SeekForward:
            // Копится: нажали дважды - уехали вдвое дальше. Исполняет
            // Core0, когда выход погаснет.
            if (orch.playing) {
                player::state::seek_forward(kSeekStepFrames);
            }
            break;
        // Назад движок не умеет: секвенсор к нулю не возвращается.
        default:
            break;
    }
}

ConfigModeServe s_config_mode = nullptr;

void serve_configurator(SessionOrchestrator& orch) {
    uint8_t* const page = platform::config_rom_page();
    if (page != nullptr && s_config_mode != nullptr) s_config_mode(orch.protocol, page);
}

} // namespace

bool SOUNDSINTH_HOT_PATH(load_next_planned_sample)(SessionOrchestrator& orch, bool prefetch) {
    player::load::ProgressiveLoader& pl = orch.track.plan;
    if (pl.plan_count == 0 || orch.current_bus_source == nullptr) return false;
    // Сессию бросили: RESET хоста или сброс машины (ожидание окна оборвано).
    if (orch.reset_by_host || orch.current_bus_source->aborted()) return false;
    // Очередь пройдена - дальше только повторный проход. Не было ни
    // вытеснения, ни отказа - возвращать нечего, и шаг кончается здесь, в
    // SRAM, без захода в загрузчик во флеше. Иначе - не чаще раза в
    // kRescanIntervalUs: на витке Core1 шаг иначе крутился бы постоянно.
    if (pl.plan_next >= pl.plan_count) {
        if (pl.evicted == 0 && pl.plan_failed == 0) return false;
        const uint32_t now_us = platform::mono_us();
        if (now_us - orch.track.last_rescan_us < kRescanIntervalUs) return false;
        orch.track.last_rescan_us = now_us;
    }

    const uint16_t pos = player::state::g_order_pos.load(std::memory_order_acquire);
    pl.no_eviction =
        prefetch || player::load::progressive_eviction_blocked(orch.track.load_result.duration.position_goes_back, orch.track.load_result.total_frames,
                                                               player::state::g_playback_frames.load(std::memory_order_relaxed));
    const player::load::SamplesInUse in_use{player::state::g_samples_in_use, player::state::kSamplesInUseBits};
    const uint16_t evicted_before  = pl.evicted;
    const bool queue_open          = pl.plan_next < pl.plan_count;
    uint16_t idx                   = 0;
    const char* reason             = nullptr;
    const uint32_t step_started_us = platform::mono_us();
    const player::load::ProgressiveStep step =
        player::load::progressive_load_next(pl, player::state::g_track_memory, pos, in_use, &load_planned_sample, &orch, &idx, &reason);
    // Весь шаг - один оборот внешнего цикла: всё это время стоят проверка
    // "доиграл" и позиция хосту.
    const uint32_t step_us = platform::mono_us() - step_started_us;
    if (step_us > orch.track.longest_step_us) {
        orch.track.longest_step_us     = step_us;
        orch.track.longest_step_sample = idx;
    }
    if (step == player::load::ProgressiveStep::Waiting || step == player::load::ProgressiveStep::Done) {
        return false;
    }

    publish_load_progress(orch);
    if (pl.evicted != evicted_before && (evicted_before == 0 || pl.evicted / kEvictLogStep != evicted_before / kEvictLogStep)) {
        log_evictions(orch, pos);
    }
    if (step == player::load::ProgressiveStep::Failed) log_load_failure(orch, idx, reason);
    // Конец очереди плана - один раз, на шаге, который взял её последнюю
    // запись. Дальше шаги - повторный проход.
    if (queue_open && pl.plan_next >= pl.plan_count) finish_plan(orch);
    return true;
}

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
    // После START хосту уходит Loading нового трека, а не Playing прошлого.
    if (orch.background_load && !orch.session_pending) send_position_if_due(orch, platform::mono_us());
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
SOUNDSINTH_ALWAYS_INLINE void hand_over_track_memory(SessionOrchestrator& orch) {
    // Плеер GS начал загрузку модуля: план и фоновая догрузка прошлого
    // трека закрываются, иначе они вытесняли бы и грузили по чужому плану
    // поверх модуля.
    if ((orch.playing || orch.track.plan.plan_count != 0) && gs::bridge_track_memory_requested()) {
        drop_track(orch, "the GS player (#30)");
    }
    // Живой режим просит память трека, в которую пишет фоновая догрузка: сеанс
    // закрыть до разрешения, иначе список свободных страниц пересоберут посреди записи.
    if (player::live::track_memory_requested()) {
        if (orch.playing) drop_track(orch, "live MIDI");
        gs::bridge_track_memory_taken();
        player::live::track_memory_grant();
    }
    // Живой режим снял файловый трек: Ended сразу, пока кадры сравнимы с длиной
    // файла. После выхода g_playback_frames - от живого движка, конец не наступит
    // или придёт с чужим временем.
    if (orch.playing && player::live::session_active()) {
        if (!orch.track.ended_notified) notify_ended(orch, player::state::g_playback_frames.load(std::memory_order_relaxed), false);
        orch.playing                        = false;
        orch.track.load_result.total_frames = 0;
    }
}

// Трек играет: конец (Ended один раз) или позиция хосту, нагрузка и
// индикаторы. Встроено в виток.
SOUNDSINTH_ALWAYS_INLINE void serve_track_end(SessionOrchestrator& orch, EngineLoadWatch& load_watch, uint32_t now) {
    // Ended один раз - по g_song_ended или длительности: иначе трек идёт по кругу
    // и плагин не уходит дальше. В живом режиме конца нет: длина - от снятого
    // файла, а признак конца глушил бы сеанс до следующего трека.
    const uint32_t played = player::state::g_playback_frames.load(std::memory_order_relaxed);
    const bool song_ended = player::state::g_song_ended.load(std::memory_order_relaxed);
    const bool finished =
        !player::live::session_active() && (song_ended || (orch.track.load_result.total_frames > 0 && played >= orch.track.load_result.total_frames));
    if (finished) {
        // Сначала заглушить выход, потом сообщить: секвенсор уже ушёл на
        // restart_position и играет трек второй раз, начало слышно поверх
        // затихающего конца, пока хост не закроется.
        player::state::mark_playback_finished();
        if (!orch.track.ended_notified) notify_ended(orch, played, song_ended);
    } else {
        send_position_if_due(orch, now);
    }

    update_engine_load(orch, load_watch, now);
    send_meters_if_updated(orch);
}

} // namespace

void SOUNDSINTH_HOT_PATH(session_orchestrator_run)(SessionOrchestrator& orch) {
    player::state::g_bank.serve = &serve_without_wait;
    // Флеш-банк читает живой MIDI: сэмпл - до 16.8 мс одним чтением, без
    // обслуживания заказы карты и шина всё это время ждут.
    player::state::g_flash_bank.serve = &serve_without_wait;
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

    orch.last_position_us = platform::mono_us();
    // Прошлые значения монотонных счётчиков нагрузки: период усреднения
    // задаёт этот цикл.
    EngineLoadWatch load_watch = engine_load_watch_now(orch.last_position_us);
    uint32_t stops_seen        = g_music_stop_req.load(std::memory_order_relaxed);
    uint32_t gs_resets_seen    = g_gs_reset_req.load(std::memory_order_relaxed);
    for (;;) {
        if (const uint32_t r = g_music_stop_req.load(std::memory_order_acquire); r != stops_seen) {
            stops_seen       = r;
            const uint32_t g = g_gs_reset_req.load(std::memory_order_relaxed);
            stop_music(orch, g != gs_resets_seen);
            gs_resets_seen = g;
        }
        hand_over_track_memory(orch);
        // Эмуляция GS: разобрать накопленный модуль. Здесь, а не в прерывании:
        // снос прежнего движка - десятки миллисекунд, разбор - единицы.
        count_core1_loop();
        g_core1_phase.store(Core1Phase::Loop, std::memory_order_relaxed);
        mark_core1_step(Core1Step::GsPoll);
        gs::bridge_poll();
        const uint32_t now = platform::mono_us();
        mark_core1_step(Core1Step::Watch);
        watch_core0(now);
        watch_playback(orch, now);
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

        if (orch.playing && !orch.session_pending) serve_track_end(orch, load_watch, now);

        if (!orch.session_pending) {
            // Фоновая догрузка - шаг за проход цикла: между шагами шина
            // обслуживается, next/prev/ESC работают. Сэмплы файла, журнал VGM и
            // кольцо MP3 идут от хоста - только пока он в плеере; сэмплы .mid -
            // из банка на карте, без хоста. Модулю чипа догружать нечего.
            const player::load::TrackFormat f = orch.track.load_result.format;
            const bool from_host              = f != player::load::TrackFormat::Midi && f != player::load::TrackFormat::Chiptune &&
                                   (f != player::load::TrackFormat::Vgm || orch.track.vgm_loading != nullptr);
            const bool host_here = platform::mono_us() - hal::host_last_seen_us() < kHostGoneUs;
            if (orch.playing && from_host && host_here != orch.host_here) {
                orch.host_here = host_here;
                log_host_presence(host_here);
            }
            // Живая подгрузка - перед плановой: её ждёт нота, которая уже
            // выписана в строку, а план грузит впрок.
            mark_core1_step(Core1Step::LiveServe);
            bool loaded = player::live::serve_requests();
            if (!loaded && orch.playing && (host_here || !from_host)) {
                mark_core1_step(Core1Step::PlanLoad);
                orch.background_load = true;
                loaded               = orch.track.needs_feed() ? stream_feed(orch) : load_next_planned_sample(orch);
                orch.background_load = false;
            }
            mark_core1_step(Core1Step::IdleWait);
            if (!loaded) hal::idle_wait(kSleepMaxUs);
            continue;
        }
        // Новая сессия: состояние прошлого трека снимает close_session_source,
        // g_song_ended и g_playback_finished - track_load_begin.
        mark_core1_step(Core1Step::RunSession);
        if (run_session(orch)) orch.last_position_us = platform::mono_us();
    }
}

} // namespace machine