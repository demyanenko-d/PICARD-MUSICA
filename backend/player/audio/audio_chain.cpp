// SPDX-License-Identifier: MIT
// Звуковая цепочка плеера: движок, задача рендера, микшер и вывод.

#include "player/audio/audio_chain.h"

#include <cinttypes>
#include <cstdio>
#include <new> // размещающий new для движка и задачи рендера

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "platform/os.h"
#include "util/single_writer.h"

#include "core/audio/mixbus.h"
#include "core/audio/stream_track.h"
#include "core/sequencer/tracker_engine.h"
#include "core/voice/voice.h" // счётчики голоса для диагностики

#include "player/hal/audio_out.h"
#include "player/settings.h"
#include "player/hal/flash_cache.h"
#include "player/state/playback.h"
#include "player/state/telemetry.h"
#include "player/state/track.h"
#include "player/audio/buffer_pool.h"
#include "player/audio/render_task.h"
#include "player/audio/sequencer_task.h"
#include "player/audio/sound_provider.h"
#include "player/base/config.h"
#include "player/live/live_session.h"
#include "player/audio/test_tone.h"

namespace player::audio {
namespace {

// Поставщики звука рядом с треком: заполняются до старта задачи, дальше
// только читаются. Обход - по всей таблице с пропуском пустых: длина
// constexpr, цикл разворачивается без счётчика.
const SoundProvider* s_providers[kSoundProvidersMax];

uint32_t providers_heard() {
    uint32_t n = 0;
    for (const SoundProvider* p : s_providers) {
        if (p != nullptr) n += p->heard();
    }
    return n;
}
bool providers_active() {
    for (const SoundProvider* p : s_providers) {
        if (p != nullptr && p->active()) return true;
    }
    return false;
}
// Холодные: раз на трек или на смену уровней.
SOUNDSINTH_NOINLINE uint32_t providers_track_gain() {
    uint32_t g = soundsinth::audio::kTrackGainUnity;
    for (const SoundProvider* p : s_providers) {
        if (p != nullptr) g = (g * p->track_gain()) >> soundsinth::audio::kTrackGainShift;
    }
    return g;
}
SOUNDSINTH_NOINLINE void providers_on(bool on) {
    for (const SoundProvider* p : s_providers) {
        if (p != nullptr) p->sources_on(on);
    }
}
SOUNDSINTH_NOINLINE void providers_set_out_rate() {
    for (const SoundProvider* p : s_providers) {
        if (p != nullptr) p->set_out_rate(hal::audio_out_rate_millihz(), soundsinth::kSampleRateHz);
    }
}

// --- Движок и задача рендера без кучи ---
//
// Оба пересоздаются на каждый трек. Хранилище статическое: объект строится
// размещающим new и разрушается явным вызовом деструктора.
// sizeof(TrackerEngine) считает компилятор: рост движка (массивы по
// SOUNDSINTH_MAX_VOICES) даёт ошибку линковки, а не панику malloc; что у
// движка нет членов с кучей, проверяет static_assert у класса.
alignas(soundsinth::engine::TrackerEngine) uint8_t s_engine_storage[sizeof(soundsinth::engine::TrackerEngine)];
alignas(RenderTask) uint8_t s_render_task_storage[sizeof(RenderTask)];
alignas(SequencerTask) uint8_t s_sequencer_task_storage[sizeof(SequencerTask)];
// Пул буферов вывода живёт всё время работы, но строится в задаче: его
// очереди - объекты ОС. Локальная переменная задачи не годится, буферы
// внутри объекта (6 КБ).
alignas(BufferPool) uint8_t s_pool_storage[sizeof(BufferPool)];
// Микшер - тоже не локальная переменная задачи: два с лишним килобайта в
// кадре, а кадр этот самый глубокий у app_task. Живёт он всё время работы,
// как и пул.
alignas(soundsinth::audio::MixBus) uint8_t s_mix_storage[sizeof(soundsinth::audio::MixBus)];
// Измеритель выхода микшера: пики и снимок под спектр. Считается, когда
// клиент заказал VU или спектр.
soundsinth::audio::Meter s_meter;

// Средняя полифония за период опроса телеметрии. Копятся сумма и число
// замеров: период задаёт читатель. Счётчики монотонные, сбрасывать их
// отсюда нельзя - гонка с читателем. Замер - тик движка или, у VGM, вызов
// источника шины; голоса живых чипов шины - вместе с ними (у VGM живые
// чипы выключены). Писатель один - load и store, без ldrex/strex. Во
// флеше: зовётся раз в тик или раз в буфер потока, место в SRAM дороже.
SOUNDSINTH_NOINLINE void count_voices(uint32_t voices) {
    voices += providers_heard();
    util::single_writer_add(state::g_voice_count_ticks, 1);
    util::single_writer_add(state::g_voice_count_sq_sum, voices * voices);
    // Пик: "поднять, если больше", без цикла compare-exchange: гонка безобидна,
    // а цикл на горячем пути не нужен.
    if (voices > state::g_voice_count_peak.load(std::memory_order_relaxed)) {
        state::g_voice_count_peak.store(voices, std::memory_order_relaxed);
    }
}

// TickObserver движка: раз за тик из задачи тика (или из рендера при
// SOUNDSINTH_TICK_IN_RENDER) публикует для другого ядра карту занятых
// сэмплов, позицию, строку и полифонию. g_order_pos пишется после карты:
// читатель, увидевший новую позицию, видит и её карту (обратный порядок
// позволил бы вытеснить сэмпл, только что зазвучавший в этом тике).
// Сэмплы с индексом >= kSamplesInUseBits в карту не попадают, читатель
// считает их всегда занятыми.
void SOUNDSINTH_HOT_PATH(publish_tick_state)(void* user, uint16_t order_pos, const uint16_t* sample_indices, uint8_t count) {
    uint32_t bits[state::kSamplesInUseWords] = {};
    for (uint8_t i = 0; i < count; ++i) {
        const uint16_t idx = sample_indices[i];
        if (idx < state::kSamplesInUseBits) bits[idx / 32u] |= (1u << (idx % 32u));
    }
    for (uint16_t w = 0; w < state::kSamplesInUseWords; ++w) {
        state::g_samples_in_use[w].store(bits[w], std::memory_order_relaxed);
    }
    state::g_order_pos.store(order_pos, std::memory_order_release);
    // Строка паттерна для команд #61/#62 эмуляции GS и полифония - от движка:
    // он приходит сюда пользовательским указателем. Наблюдателя ставит одна
    // строка и всегда с движком, поэтому проверки на пустой указатель нет.
    // count - длина карты сэмплов, она бывает больше числа звучащих голосов.
    const auto* engine = static_cast<const soundsinth::engine::TrackerEngine*>(user);
    state::g_row_pos.store(engine->current_row(), std::memory_order_relaxed);
    // Поканальная телеметрия: её показывают экраны плееров. Берутся первые
    // четыре канала - столько у MOD, и столько же просит система команд GS.
    state::g_speed.store(engine->current_speed(), std::memory_order_relaxed);
    const uint8_t tele_ch = engine->channel_count() < state::kTelemetryChannels ? engine->channel_count() : state::kTelemetryChannels;
    for (uint8_t c = 0; c < state::kTelemetryChannels; ++c) {
        const bool have = c < tele_ch;
        state::g_channel_note[c].store(have ? engine->channel_note(c) : 0u, std::memory_order_relaxed);
        state::g_channel_volume[c].store(have ? engine->channel_note_volume(c) : 0u, std::memory_order_relaxed);
    }
    count_voices(engine->active_voice_count());
}

// Индикатор сброса голосов (cull_level): последний счётчик движка, время
// последнего сброса, был ли сброс вообще.
struct CullIndicator {
    uint32_t last_culled  = 0;
    uint32_t last_cull_ms = 0;
    bool ever_culled      = false;
};

// Рукопожатие перемотки: отметка счётчика тихих проходов микшера и то, что
// она взята. waits - проходов прождано тишины: рукопожатие - единственное
// доказательство, что рендер уже не внутри источника, и ломается оно молча,
// щелчком на перемотке. Нуль - ждать не пришлось ни разу.
struct SeekWait {
    uint32_t mark  = 0;
    bool seen      = false;
    uint32_t waits = 0;
};

// Что играет: ничего, рендер без трека для живых чипов, трек движка (из
// файла или живой MIDI), поток (VGM, MP3, модуль чипа).
enum class Track : uint8_t { None, Idle, Engine, Stream };

struct AudioChain {
    BufferPool* pool                          = nullptr;
    soundsinth::audio::MixBus* mix            = nullptr;
    soundsinth::engine::TrackerEngine* engine = nullptr;
    RenderTask* render_task                   = nullptr;
    SequencerTask* sequencer_task             = nullptr;
    uint32_t seen_generation                  = 0;
    uint32_t underrun_at_build                = 0; // провалы вывода с запуска на сборке - база итога трека
    hal::ReadyStats ready_at_build{};              // запас очереди готовых на сборке - база итога трека
    bool out_started = false;                      // вывод настраивается один раз за работу прошивки
    Track track      = Track::None;
    CullIndicator cull;
    SeekWait seek; // пишет только эта задача
    uint32_t held_ms = 0; // последний проход под приглушением или паузой - таймер тишины живого MIDI от него
    // Уровни трека на шине (apply_levels): лимитер и насыщение - по формату;
    // у трека из файла ещё авторегулировка и конец, их меняют на ходу.
    bool limiter      = false;
    bool soft_clip    = false;
    bool file_track   = false;
    uint8_t user_seen = 0; // state::g_user_volume, по которому выставлены уровни
};

// Трек-поток (журнал VGM, MP3): объект из арены трека, источник шины и
// счёт отыгранного. Поля пишет рендер; задача цепочки читает их выровненным
// словом.
struct StreamState {
    soundsinth::audio::StreamTrack* track = nullptr;
    uint32_t frames                       = 0;
    bool ended                            = false;
    bool live_back                        = false; // живые чипы и MIDI возвращены по концу потока
    soundsinth::audio::SoundSource source{};
    uint32_t built_us = 0; // момент сборки и занятость рендера на нём - для доли ядра за трек
    uint32_t busy_us  = 0;
};
StreamState s_stream;

void stream_render_add(void*, int32_t* mix_l, int32_t* mix_r, uint32_t n) {
    soundsinth::audio::StreamTrack& t = *s_stream.track;
    const uint32_t was                = t.starved != nullptr ? t.starved(t.self) : 0u;
    if (!t.render_add(t.self, mix_l, mix_r, n)) s_stream.ended = true;
    const uint32_t dry  = t.starved != nullptr ? t.starved(t.self) - was : 0u;
    s_stream.frames    += n - (dry < n ? dry : n);
    state::g_stream_starved.store(dry != 0, std::memory_order_relaxed);
    count_voices(t.heard(t.self));
}

bool has_track(const AudioChain& chain) {
    return chain.track == Track::Engine || chain.track == Track::Stream;
}

// Уровень трека на шине: лимитер и насыщение - по формату, авторегулировка -
// по настройке AUTO_VOLUME (пики после неё держит лимитер; компрессор
// остаётся только у формата с лимитером), кадр конца и затухание перед ним.
void set_track_levels(soundsinth::audio::MixBus& mix, bool limiter, bool soft_clip, bool auto_volume, uint32_t end_frame, uint32_t end_fade) {
    mix.set_end_frame(end_frame);
    mix.set_end_fade(end_fade);
    mix.set_auto_volume(auto_volume);
    state::g_auto_volume_on.store(auto_volume, std::memory_order_relaxed);
    mix.set_limiter(limiter || auto_volume);
    mix.set_compressor(SOUNDSINTH_MIDI_COMPRESSOR_THRESHOLD, limiter ? SOUNDSINTH_MIDI_COMPRESSOR_AMOUNT : 0);
    mix.set_soft_clip(soft_clip);
    mix.set_highpass_hz(soundsinth::audio::MixBus::kHighpassHz, soundsinth::kSampleRateHz);
}

// Громкость клиента по шагу 1..7, q12; шаг 0 - не задана.
constexpr uint16_t kUserGain[state::kUserVolumeStepMask + 1u] = {4096, 205, 410, 819, 1434, 2048, 2867, 4096};

uint16_t user_gain(uint8_t user) {
    return kUserGain[user & state::kUserVolumeStepMask];
}

// Уровни трека по полям цепочки. У трека из файла конец и затухание - из
// загрузки, авторегулировка - от клиента, не задал - из настроек; у
// остальных их нет.
void apply_levels(AudioChain& chain) {
    const uint8_t user = state::g_user_volume.load(std::memory_order_relaxed);
    chain.user_seen    = user;
    if (!chain.file_track) {
        set_track_levels(*chain.mix, chain.limiter, chain.soft_clip, false, 0, 0);
        return;
    }
    const bool autov = user != 0 ? (user & state::kUserVolumeAutoBit) != 0 : player::settings().auto_volume != 0;
    set_track_levels(*chain.mix, chain.limiter, chain.soft_clip, autov, state::g_track_end_frame.load(std::memory_order_relaxed),
                     state::g_track_end_fade.load(std::memory_order_relaxed));
}

void set_levels(AudioChain& chain, bool limiter, bool soft_clip, bool file_track) {
    chain.limiter    = limiter;
    chain.soft_clip  = soft_clip;
    chain.file_track = file_track;
    apply_levels(chain);
}

// Усиление трека: громкость клиента (у движка - только трека из файла),
// у движка ещё и усиление поставщиками звука.
uint16_t track_gain(const AudioChain& chain) {
    const uint8_t user = state::g_user_volume.load(std::memory_order_relaxed);
    if (chain.track == Track::Stream) return user_gain(user);
    return static_cast<uint16_t>((providers_track_gain() * user_gain(chain.file_track ? user : 0u)) >> soundsinth::audio::kTrackGainShift);
}

// Паузы между проходами цикла. Потолок холостой паузы задаёт кольцо записей
// в порт A AY: поток начинается под играющим треком, и пауза длиннее
// ёмкости кольца теряет его начало.
constexpr uint32_t kPollBriskMs = 5;
constexpr uint32_t kPollIdleMs  = kAudioPollIdleMs;
// VU и спектр клиенту - раз в 20 мс (кадр экрана), максимум полос за период.
// Спектр - раз в 10 мс по окну 11.6 мс, без пропусков. Задача цикла
// приоритетом ниже рендера и звук не задерживает.
constexpr uint32_t kMeterPeriodMs = 20;
constexpr uint32_t kSpectrumHopMs = 10;

// Пришёл ли срок due; если да - следующий на step дальше. Ровный шаг
// держится от прошлого срока, отставший на шаг и больше - от ms.
bool step_due(uint32_t& due, uint32_t ms, uint32_t step) {
    const int32_t late = static_cast<int32_t>(ms - due);
    if (late < 0) return false;
    due = late < static_cast<int32_t>(step) ? due + step : ms + step;
    return true;
}

// VU и максимум полос за период - другому ядру.
void publish_meter_values() {
    uint8_t l = 0;
    uint8_t r = 0;
    s_meter.take_vu(l, r);
    state::g_vu.store(l | (static_cast<uint32_t>(r) << 8), std::memory_order_relaxed);
    uint8_t bands[soundsinth::audio::kSpectrumBands];
    if (s_meter.take_spectrum(bands)) {
        static_assert(state::kSpectrumWords * 4u == soundsinth::audio::kSpectrumBands, "four bands per spectrum word");
        for (uint32_t w = 0; w < state::kSpectrumWords; ++w) {
            state::g_spectrum[w].store(bands[4 * w] | (bands[4 * w + 1] << 8) | (bands[4 * w + 2] << 16) | (static_cast<uint32_t>(bands[4 * w + 3]) << 24),
                                       std::memory_order_relaxed);
        }
    }
    // Клиент забирает по смене счётчика, без своего таймера.
    util::single_writer_add(state::g_meter_seq, 1u, std::memory_order_release);
}

// Измерители выхода - другому ядру, пока их заказывает клиент. Возвращает,
// через сколько мс следующий срок.
uint32_t publish_meters(uint32_t ms) {
    static uint32_t s_due_ms = 0;
    static uint32_t s_hop_ms = 0;
    const bool wanted        = state::g_meter_wanted.load(std::memory_order_relaxed);
    s_meter.enable(wanted);
    if (!wanted) return kPollIdleMs;
    if (step_due(s_hop_ms, ms, kSpectrumHopMs)) s_meter.analyze();
    if (step_due(s_due_ms, ms, kMeterPeriodMs)) publish_meter_values();
    const uint32_t hop = s_hop_ms - ms;
    const uint32_t due = s_due_ms - ms;
    return hop < due ? hop : due;
}

// Цена одного спектра на этой плате - в журнал при старте: снимки тишины,
// kSpectrumCostRuns прогонов. Минимум - сам расчёт, максимум - с
// прерываниями и промахами кэша флеша (его делит PSRAM).
constexpr int kSpectrumCostRuns = 20;

void log_spectrum_cost() {
    uint8_t bands[soundsinth::audio::kSpectrumBands];
    uint32_t lo  = UINT32_MAX;
    uint32_t hi  = 0;
    uint32_t sum = 0;
    for (int pass = 0; pass < kSpectrumCostRuns; ++pass) {
        const int16_t silence[2 * 64] = {};
        for (uint32_t k = 0; k < soundsinth::audio::Meter::kFft / 64u; ++k) {
            s_meter.feed(silence, 64);
        }
        const uint32_t started = platform::mono_us();
        s_meter.take_spectrum(bands);
        const uint32_t us  = platform::mono_us() - started;
        lo                 = us < lo ? us : lo;
        hi                 = us > hi ? us : hi;
        sum               += us;
    }
    debug_logf("meter: spectrum of %u samples takes %" PRIu32 "..%" PRIu32 " us, mean %" PRIu32 "\n", static_cast<unsigned>(soundsinth::audio::Meter::kFft), lo,
               hi, sum / 20u);
}

// Затухший буфер встаёт в канал вывода не позже чем через min(D + 2, N - 1)
// окончаний буфера: доигрывающий, заряженный, очередь готовых и буфер в
// руках RenderTask. Запас - ещё буфер.
constexpr uint32_t kFadeWaitMs = 30;
constexpr uint32_t kFadeBuffersAhead =
    SOUNDSINTH_RENDERED_QUEUE_DEPTH + 2u < SOUNDSINTH_AUDIO_BUFFER_COUNT - 1u ? SOUNDSINTH_RENDERED_QUEUE_DEPTH + 2u : SOUNDSINTH_AUDIO_BUFFER_COUNT - 1u;
static_assert((kFadeBuffersAhead + 1u) * SOUNDSINTH_AUDIO_BUFFER_FRAMES * 1000000u / soundsinth::kSampleRateHz <= kFadeWaitMs * 1000u,
              "faded buffer does not reach the output before silence: raise kFadeWaitMs");

// Диагностика тайминга тиков, голосов и памяти (active_voices, underrun,
// max_tick_us, ns_per_voice_sample, decode_per_1k_vs,
// raw8_jumps_per_1k_vs, step_clamp). Включается SOUNDSINTH_AUDIO_DIAG
// (уровни 0/1/2).
//
// Уровень 2 включает уровень 1 (>= 1): о провале вывода нужна немедленная
// строка, а не через период строки diag.
#if SOUNDSINTH_AUDIO_DIAG >= 1
// debug_log() пишет в кольцо без блокировок и прерывания не глушит.
void log_underruns(uint32_t voices, uint32_t missed) {
    static uint32_t s_last_underrun = 0;
    static uint32_t s_last_late     = 0;
    static uint32_t s_last_missed   = 0;
    const uint32_t underrun_total   = hal::audio_out_underruns();
    const uint32_t late             = hal::audio_out_late();
    if (underrun_total == s_last_underrun && late == s_last_late && missed == s_last_missed) return;
    char u[160];
    // bg - сколько провалов вывода из всех случилось, пока сэмпл догружался
    // фоном. Все под догрузкой - конкуренция за память, а не битые
    // сэмплы; вне догрузки - дело в данных или в полифонии. late -
    // опоздания вывода больше чем на буфер: пул тут ни при чём. live_miss -
    // буферы, ушедшие на вывод без живых чипов (задачу живых источников не
    // пустили).
    std::snprintf(u, sizeof(u), "underrun: total=%" PRIu32 " (+%" PRIu32 ") bg=%" PRIu32 " late=%" PRIu32 " live_miss=%" PRIu32 " active_voices=%" PRIu32 "\n",
                  underrun_total, underrun_total - s_last_underrun, hal::audio_out_underruns_bg(), late, missed, voices);
    debug_log(u);
    s_last_underrun = underrun_total;
    s_last_late     = late;
    s_last_missed   = missed;
}
#endif // SOUNDSINTH_AUDIO_DIAG >= 1

#if SOUNDSINTH_AUDIO_DIAG == 2
// Строка diag. head - начало строки: "diag:" раз в период, "diag total:" с
// кадрами трека на сносе. Печать не глушит прерывания (кольца debug_log):
// вывод и вытеснение этой задачи задачей RenderTask с приоритетом выше
// работают во время печати.
SOUNDSINTH_NOINLINE void print_diag(const char* head, const AudioChain& chain, uint32_t underrun_base, const hal::ReadyStats& ready_base) {
    const soundsinth::engine::TrackerEngine& engine = *chain.engine;
    const soundsinth::audio::MixBus& mix            = *chain.mix;
    const uint32_t underrun_total                   = hal::audio_out_underruns();
    const uint64_t voice_samples                    = engine.voice_sample_count();
    auto per_1k_vs = [voice_samples](uint64_t n) { return voice_samples > 0 ? static_cast<uint32_t>(1000ull * n / voice_samples) : 0u; };
    const soundsinth::engine::VoiceDebugCounters vdc = soundsinth::engine::voice_debug_counters();
    // Счётчик тиков пишет задача секвенсора, читается без атомика:
    // выровненное 32-битное слово читается одной командой.
    const uint32_t seq_ticks = chain.sequencer_task != nullptr ? chain.sequencer_task->ticks() : 0;

    // Буферы строк статические, а не на стеке: их почти килобайт, и лежат
    // они в самом глубоком кадре задачи - через snprintf с плавающей
    // точкой. Зовут print_diag только отсюда, из одной задачи.
    //
    // Запас очереди готовых за период или трек: сколько раз, забирая буфер,
    // вывод застал в очереди 0/1/.. готовых. 0 - заминка.
    static char s_ready_text[48];
    {
        const hal::ReadyStats now = hal::audio_out_ready_stats();
        uint32_t at               = 0;
        for (uint32_t k = 0; k < hal::kReadyBins && at < sizeof(s_ready_text); ++k) {
            const int n = std::snprintf(s_ready_text + at, sizeof(s_ready_text) - at, "%s%" PRIu32, k ? "/" : "", now.ready[k] - ready_base.ready[k]);
            if (n < 0) break;
            at += static_cast<uint32_t>(n);
        }
    }

    // Ключи строки: load - загрузка рендера сейчас (Q8 -> %), ею управляется
    // сброс голосов, остальное накопительное с начала трека; clipped -
    // клиппинг на выходе микшера: на слух перегруз и провалы вывода неразличимы,
    // а лечатся противоположно; at_worst -
    // голоса и триггеры в самом дорогом advance_tick(); ticks - тиков
    // сделано задачей секвенсора: стоящий секвенсор и стоящий рендер по
    // остальным числам одинаковы; raw8_jumps_per_1k_vs - прыжки прямых
    // кодеков на 1000 голосо-сэмплов: они обходят decode_and_advance() и в
    // decode_per_1k_vs не видны; step_clamp - сколько раз voice.step прижат
    // к потолку в step_from_double(), должно быть 0: ненулевое - портаменто,
    // уводящее linear_pitch за диапазон приведения double -> uint32_t.
    // Худший случай формата - около 600 байт.
    static char s_diag_text[640];
    // Одна строка тремя частями: голоса и бюджет; микшер и тик; цена голоса
    // и очередь. Смещение копится, как у s_ready_text.
    uint32_t at = 0;
    auto grew   = [&at](int n) { at += n > 0 ? static_cast<uint32_t>(n) : 0u; };
    grew(std::snprintf(s_diag_text, sizeof(s_diag_text),
                       "%s active_voices=%" PRIu32 " peak=%" PRIu32 " underrun=%" PRIu32 " (+%" PRIu32 ") load=%" PRIu32 "%% budget=%" PRIu32 " culled=%" PRIu32
                       " nna_steals=%" PRIu32 " no_sample=%" PRIu32 " unlisted=%" PRIu32 " demand_peak=%" PRIu32 " ",
                       head, engine.active_voice_count(), engine.peak_active_voice_count(), underrun_total, underrun_total - underrun_base,
                       (engine.render_load_q8() * 100u) >> 8, uint32_t{engine.voice_budget()}, engine.voices_culled(), engine.nna_steals(),
                       engine.triggers_without_sample(), engine.voices_unlisted(), engine.voice_demand_peak()));
    if (at < sizeof(s_diag_text)) {
        grew(std::snprintf(s_diag_text + at, sizeof(s_diag_text) - at,
                           "clipped=%" PRIu32 " (run %" PRIu32 ") jumps=%" PRIu32 " (max %" PRIu32 ") max_tick_us=%" PRIu32 " ticks=%" PRIu32
                           " at_worst(voices=%" PRIu32 ",trig=%" PRIu32 ",row0=%" PRIu32 ") max_trig=%" PRIu32 " ",
                           mix.clipped_frames(), mix.longest_clip_run(), mix.jumps(), mix.max_jump(), engine.max_tick_duration_us(), seq_ticks,
                           engine.active_voice_count_at_worst_tick(), engine.voice_triggers_at_worst_tick(),
                           uint32_t{engine.worst_tick_at_row_start() ? 1u : 0u}, engine.max_voice_triggers_per_tick()));
    }
    if (at < sizeof(s_diag_text)) {
        std::snprintf(s_diag_text + at, sizeof(s_diag_text) - at,
                      "ns_per_voice_sample=%" PRIu32 " decode_per_1k_vs=%" PRIu32 " raw8_jumps_per_1k_vs=%" PRIu32 " step_clamp=%" PRIu32
                      " ready_at_pull=%s queue=%" PRIu32 "/%u full=%" PRIu32 "\n",
                      per_1k_vs(engine.voice_loop_total_us()), per_1k_vs(vdc.decode_calls), per_1k_vs(vdc.direct_jumps), vdc.step_clamps, s_ready_text,
                      engine.voice_queue_peak(), static_cast<unsigned>(soundsinth::engine::kVoiceQueueCapacity), engine.voice_queue_full());
    }
    debug_log(s_diag_text);
    // Доли времени рендера с начала трека, в промилле: тик (секвенсор,
    // эффекты, арбитр), голоса (цикл голосов и сведение), остальное (шины
    // эффектов, ревербератор, хорус).
    const uint32_t render_us = engine.render_total_us();
    if (render_us > 0) {
        const uint32_t tick_pm  = static_cast<uint32_t>((static_cast<uint64_t>(engine.tick_total_us()) * 1000u) / render_us);
        const uint32_t voice_pm = static_cast<uint32_t>((static_cast<uint64_t>(engine.voice_loop_total_us()) * 1000u) / render_us);
        debug_logf("%s render_us=%" PRIu32 " tick_permille=%" PRIu32 " voices_permille=%" PRIu32 " rest_permille=%" PRIu32 "\n", head, render_us, tick_pm,
                   voice_pm, tick_pm + voice_pm < 1000u ? 1000u - tick_pm - voice_pm : 0u);
    }
    // Из чего сложился самый большой промежуток между готовыми буферами.
    // Очередь готовых - передышка убежавшего вперёд рендера, а не заминка;
    // заминка - это отрисовка длиннее буфера и ожидание ядра.
    if (chain.render_task != nullptr) {
        const RenderTask& rt = *chain.render_task;
        const uint32_t gap   = rt.worst_gap_us();
        const uint32_t wait  = rt.worst_gap_wait_us();
        const uint32_t rend  = rt.worst_gap_render_us();
        const uint32_t push  = rt.worst_gap_push_us();
        const uint32_t spent = wait + rend + push;
        // Буфер строки diag: строка длиннее 192 байт буфера debug_logf, а
        // debug_log уже скопировал прошлую в кольцо.
        std::snprintf(s_diag_text, sizeof(s_diag_text),
                      "render: buffer max %" PRIu32 " us (buffer lasts %" PRIu32 "); gap %" PRIu32 " = ready queue %" PRIu32 " + free buffer %" PRIu32
                      " + render %" PRIu32 " + core %" PRIu32 "\n",
                      rt.worst_render_us(), SOUNDSINTH_AUDIO_BUFFER_FRAMES * 1000000u / soundsinth::kSampleRateHz, gap, push, wait, rend,
                      gap > spent ? gap - spent : 0u);
        debug_log(s_diag_text);
    }
}

// Раз в kDiagPeriodMs x SOUNDSINTH_LOG_RARITY мс из цикла app_task.
constexpr uint32_t kDiagPeriodMs = 3000;

void log_diag(const AudioChain& chain) {
    static uint32_t s_last_diag_ms          = 0;
    static uint32_t s_underrun_at_last_diag = 0;
    static hal::ReadyStats s_ready_at_last_diag{};
    const uint32_t ms = platform::mono_ms();
    if (ms - s_last_diag_ms < kDiagPeriodMs * SOUNDSINTH_LOG_RARITY) return;
    const uint32_t underrun_total     = hal::audio_out_underruns();
    const hal::ReadyStats ready_total = hal::audio_out_ready_stats();
    print_diag("diag:", chain, s_underrun_at_last_diag, s_ready_at_last_diag);
    s_last_diag_ms          = ms;
    s_underrun_at_last_diag = underrun_total;
    s_ready_at_last_diag    = ready_total;
}

// Итог трека на сносе: последние до 24 с трека в периодическую строку не
// попадают. +N у underrun и готовые при заборе - за трек.
void log_diag_track_end(const AudioChain& chain) {
    char head[48];
    std::snprintf(head, sizeof(head), "diag total: frames=%" PRIu32, chain.engine->elapsed_frames());
    print_diag(head, chain, chain.underrun_at_build, chain.ready_at_build);
}
#endif // SOUNDSINTH_AUDIO_DIAG == 2

// Счётчики микшера за трек. "clipped" - кадры, где сумма ушла за int16;
// "soft" - из них прошедшие кривую насыщения (у трекеров она выключена, там
// полка). Лимитер работает до шкалы и в эти счётчики не попадает.
void log_mix_track_stats(const soundsinth::audio::MixBus& mix) {
    debug_logf("bus: clipped=%" PRIu32 " run=%" PRIu32 " jumps=%" PRIu32 " max=%" PRIu32 " soft=%" PRIu32 "\n", mix.clipped_frames(), mix.longest_clip_run(),
               mix.jumps(), mix.max_jump(), mix.soft_clipped_frames());
    // Усиление авторегулировки к концу трека, десятые доли дБ (удвоение - 6.02 дБ).
    constexpr int32_t kCentiDbPerOctave  = 602;
    constexpr int32_t kLogUnitsPerOctave = 65536; // единица auto_gain_log
    if (const int32_t tenths = mix.auto_gain_log() * kCentiDbPerOctave / (kLogUnitsPerOctave * 10); tenths != 0) {
        debug_logf("auto volume: gain %s%d.%d dB at the track end\n", tenths < 0 ? "-" : "+", static_cast<int>(tenths < 0 ? -tenths : tenths) / 10,
                   static_cast<int>(tenths < 0 ? -tenths : tenths) % 10);
    }
    if (mix.limited_frames() != 0) {
        debug_logf("limiter: frames under gain reduction %" PRIu32 ", gain fell to %" PRIu32 "/32768\n", mix.limited_frames(), mix.min_gain_q15());
    }
}

// Тишина снимается до RenderTask: первые буферы задача рендерит сразу, и
// режим тишины выбросил бы их - трек начался бы с кадра 256 ступенькой.
// Задачу тика движку заводит make_engine, до рендера.
// true - вывод стартовал сейчас (он стартует раз за работу).
bool start_render(AudioChain& chain) {
    hal::audio_out_set_silent(false);
    chain.render_task = new (s_render_task_storage) RenderTask(*chain.mix, *chain.pool);
    if (chain.out_started) return false;
    hal::audio_out_start(*chain.pool, soundsinth::kSampleRateHz);
    providers_set_out_rate();
    chain.out_started = true;
    return true;
}

// Движок поверх g_song - источником шины. Сброс лишних голосов при
// перегрузке включается здесь, а не в движке: TrackerEngine стартует с
// выключенным, чтобы тесты и pc_player оставались побитово
// воспроизводимыми. row - строки живого потока, у трека из файла nullptr.
void make_engine(AudioChain& chain, soundsinth::engine::TrackerEngine::LiveRowFn row, void* row_user) {
    const PlayerSettings& s = player::settings();
    const bool live         = row != nullptr;
    const uint32_t start    = live ? 0u : state::g_start_order.load(std::memory_order_relaxed);
    const bool mod_steps    = s.mod_interpolation == 0;
    chain.engine            = new (s_engine_storage) soundsinth::engine::TrackerEngine(state::g_song, state::g_track_memory, s.mod_panning, mod_steps, start);
    chain.track             = Track::Engine;
    chain.engine->set_tick_observer(&publish_tick_state, chain.engine);
    // Сброс лишних голосов при перегрузке: если рендер не успевает, DMA
    // повторяет прошлый буфер и заикается вся музыка (filt_ace-light.it - до
    // 30 с за трек); уронить несколько тихих голосов заметно меньше.
    chain.engine->set_voice_cull_enabled(true);
    if (live) chain.engine->set_live_row_source(row, row_user);
    chain.mix->start_track();
    chain.mix->add_source(chain.engine->as_sound_source());
    // Задача тика - до рендера (start_render): рендер будит её с первого
    // буфера.
    chain.sequencer_task = new (s_sequencer_task_storage) SequencerTask(*chain.engine);
#if !SOUNDSINTH_TICK_IN_RENDER
    chain.engine->set_tick_runner(&SequencerTask::run_tick, chain.sequencer_task);
#endif
}

// Рендер без трека для поставщиков звука (живые чипы, эффекты GS): без него
// им некуда играть, пока трека нет. Сборка движка его снимает, снос - снова
// заводит.
void idle_render_start(AudioChain& chain) {
    chain.mix->start_track();
    set_levels(chain, false, false, false);
    chain.track = Track::Idle;
    start_render(chain);
    debug_log("app_task: render without a track for the sound providers\n");
}

void idle_render_stop(AudioChain& chain) {
    if (chain.track != Track::Idle) return;
    hal::audio_out_set_silent(true);
    chain.render_task->stop();
    chain.render_task->~RenderTask();
    chain.render_task = nullptr;
    chain.pool->drain_rendered();
    chain.track = Track::None;
}

// Начало сборки трека: рендер без трека снят, база провалов вывода и запаса
// очереди готовых - для итога трека.
void begin_build(AudioChain& chain) {
    idle_render_stop(chain);
    chain.underrun_at_build = hal::audio_out_underruns();
    chain.ready_at_build    = hal::audio_out_ready_stats();
}

// Итог трека-потока на сносе: отыгранные кадры, доля ядра на рендер и
// провалы вывода за трек; строку пишет вид потока.
void log_stream_track_end(const AudioChain& chain) {
    const uint32_t wall_us = platform::mono_us() - s_stream.built_us;
    const uint32_t busy_us = state::g_render_busy_us.load(std::memory_order_relaxed) - s_stream.busy_us;
    const soundsinth::audio::StreamEnd end{s_stream.frames, s_stream.ended, static_cast<uint32_t>(static_cast<uint64_t>(busy_us) * 100u / (wall_us | 1u)),
                                           hal::audio_out_underruns() - chain.underrun_at_build};
    s_stream.track->log_end(s_stream.track->self, end);
    // Кэш флеша за трек: доля попаданий и промахи в секунду - мера того, что
    // горячему коду звука тесно во флеше.
    uint64_t acc = 0;
    uint64_t hit = 0;
    hal::flash_cache_take(acc, hit);
    debug_logf("stream: flash cache hits %" PRIu32 "/1000 of %" PRIu32 " K accesses, misses %" PRIu32 " K/s\n", static_cast<uint32_t>(hit * 1000u / (acc | 1u)),
               static_cast<uint32_t>(acc / 1000u), static_cast<uint32_t>((acc - hit) * 1000u / (wall_us | 1u)));
}

// Снос по шагам: затухание, останов рендера, итог трека, разборка.
// Числа для строки сноса копят шаги.
struct TeardownStats {
    uint32_t stop_us;
    uint32_t render_stack_free;
    uint32_t sequencer_stack_free;
    uint32_t sequencer_ticks;
};

// Погасить выход за буфер и дождаться факта затухания: опоздавший рендер
// оставляет DMA повторять полногромкий буфер. kFadeWaitMs - потолок:
// вставший рендер или прерывание снос не подвешивают.
void wait_fade_out(AudioChain& chain) {
    chain.mix->fade_out();
    // И поставщики звука: ниже выход глушится целиком. Вернёт его set_muted
    // следующего трека или рендера без трека - нарастанием.
    chain.mix->set_muted(true);
    // Между шагами разбираются записи в порт A AY: вход в живой режим идёт с
    // играющего трека, и всё время сноса кольцо не читает никто. На выходе
    // из режима разбор молчит сам - там очередь пишет тик движка.
    uint32_t waited = 0;
    auto wait_step  = [&waited] {
        platform::os_task_delay_ms(kPollBriskMs);
        waited += kPollBriskMs;
        live::scan_stream_before_session(platform::mono_ms());
    };
    while (waited < kFadeWaitMs && !chain.mix->faded()) {
        wait_step();
    }
    if (!chain.mix->faded()) {
        debug_logf("teardown: fade did not finish in %" PRIu32 " ms\n", waited);
        return;
    }
    // Затухший буфер ещё в очереди к ЦАП.
    for (uint32_t i = 0; i < kFadeBuffersAhead && waited < kFadeWaitMs; ++i) {
        wait_step();
    }
}

// Заглушить выход, иначе он повторяет последние буферы: хрип на последней
// ноте до старта нового трека, а на выходе из плагина - бесконечно.
// set_silent(true) до stop() безопасен только потому, что режим тишины
// продолжает прокручивать буферы пула. Перестанет - RenderTask повиснет в
// begin_write(), stop() будет вечно ждать семафор finished_ (ParkedTask),
// задача встанет.
void stop_render(AudioChain& chain, TeardownStats& st) {
    hal::audio_out_set_silent(true);
    const uint32_t stop_started_us = platform::mono_us();
    chain.render_task->stop(
        [](uint32_t waited_ms) { debug_logf("render_task: stop waiting %" PRIu32 " ms, underrun=%" PRIu32 "\n", waited_ms, hal::audio_out_underruns()); });
    st.stop_us = platform::mono_us() - stop_started_us;
    // Запас стека постоянной задачи - за всю её жизнь, не только за трек.
    st.render_stack_free = platform::os_task_stack_unused_bytes(platform::TaskRole::Render);
    // Готовые буферы прошлого трека не должны достаться новому.
    chain.pool->drain_rendered();
}

void log_track_end(const AudioChain& chain) {
    log_mix_track_stats(*chain.mix);
    if (chain.track == Track::Stream) log_stream_track_end(chain);
#if SOUNDSINTH_AUDIO_DIAG == 2
    if (chain.track == Track::Engine) log_diag_track_end(chain);
#endif
}

// Источник - с шины, объекты трека - разрушить. Явные деструкторы вместо
// delete: память статическая (s_engine_storage).
void destroy_track(AudioChain& chain, TeardownStats& st) {
    chain.mix->remove_source(chain.track == Track::Stream ? &s_stream.source : chain.engine->as_sound_source());
    if (chain.track == Track::Stream && !s_stream.live_back) providers_on(true);
    chain.render_task->~RenderTask();
    // Секвенсор - после рендера: пока тот жив, он ждёт от него тика.
    if (chain.sequencer_task != nullptr) {
        chain.engine->set_tick_runner(nullptr, nullptr);
        chain.sequencer_task->stop();
        st.sequencer_stack_free = platform::os_task_stack_unused_bytes(platform::TaskRole::Sequencer);
        st.sequencer_ticks      = chain.sequencer_task->ticks();
        chain.sequencer_task->~SequencerTask();
        chain.sequencer_task = nullptr;
    }
    if (chain.engine != nullptr) chain.engine->~TrackerEngine();
    chain.render_task = nullptr;
    chain.engine      = nullptr;
    chain.track       = Track::None;
    state::g_stream_starved.store(false, std::memory_order_relaxed);
    // Рукопожатие перемотки - свойство снесённого трека: взятая отметка
    // тишины у нового трека дала бы второго писателя движка.
    chain.seek = SeekWait{};
}

// Снос движка по смене трека. g_teardown_requested взводят сброс клиента и
// загрузка, которой мешает движок, безусловно: ESC тоже должен заглушить
// звук.
// RenderTask останавливается до remove_source() и добавления нового
// источника: MixBus::render() из фоновой задачи не синхронизирован с
// изменением списка источников. Вывод, BufferPool и MixBus живут всё время
// работы.
void teardown_engine(AudioChain& chain) {
    const uint32_t started_us = platform::mono_us();
    TeardownStats st{};
    wait_fade_out(chain);
    stop_render(chain, st);
    log_track_end(chain);
    destroy_track(chain, st);
    // Смена поколения при живом движке гасится вместе с ним: иначе он
    // собрался бы заново из песни в памяти, возможно недогруженной.
    // Поколение читается до объявления движка мёртвым: другое ядро поднимает
    // его, только увидев false, а между двумя записями задача вытесняема.
    chain.seen_generation = state::g_song_generation.load(std::memory_order_acquire);
    state::g_engine_alive.store(false, std::memory_order_release);
    // Время сноса и метка от старта: промежуток от конца трека до звука
    // следующего складывается из строк обоих ядер.
    // Строка у предела буфера debug_logf (192 байта): новое поле - только
    // взамен старого.
    debug_logf("app_task: track torn down in %" PRIu32 " ms (stop %" PRIu32 " ms), stack free render %" PRIu32 " seq %" PRIu32 ", ticks %" PRIu32 ", t=%" PRIu32
               " ms\n",
               (platform::mono_us() - started_us) / 1000u, st.stop_us / 1000u, st.render_stack_free, st.sequencer_stack_free, st.sequencer_ticks,
               platform::mono_ms());
}

// Живой MIDI: движок поверх песни, которая рождается из потока. От файлового
// пути отличается тем, что грузить нечего - строки даёт поток, а сэмплы
// тянутся по заказам, - и тем, что конца у такого трека нет.
bool build_live_engine(AudioChain& chain, uint32_t ms) {
    if (!state::try_mark_engine_alive()) return false; // идёт загрузка с шины
    if (!live::session_begin(ms)) {
        state::g_engine_alive.store(false, std::memory_order_release);
        return false;
    }
    begin_build(chain);
    make_engine(chain, &live::live_row, live::row_user());
    // Живой поток не кончается; авторегулировка - только трекам из файла.
    set_levels(chain, state::g_song.limiter_enabled, state::g_song.soft_clip_enabled, false);
    start_render(chain);
    return true;
}

// Идущий сеанс: молчащие ноты и выход по тишине или по загрузке с шины.
void serve_live_session(AudioChain& chain) {
    // Разбор молчащих нот - до подгрузки: после неё сэмпл, дочитанный через
    // миллисекунды после ноты, выглядел бы успевшим. Время - после разбора.
    if (chain.track == Track::Engine) live::note_missing(*chain.engine);
    const uint32_t ms = platform::mono_ms();
    // Под приглушением и паузой события не приходят: тишина считается от
    // их конца, иначе приглушение дольше таймаута снесло бы сеанс с
    // программами каналов.
    if (state::g_muted.load(std::memory_order_relaxed) || state::g_playback_paused.load(std::memory_order_relaxed)) chain.held_ms = ms;
    const bool loading = state::g_song_generation.load(std::memory_order_acquire) != chain.seen_generation;
    const bool silent  = live::silent_ms(ms) >= SOUNDSINTH_LIVE_MIDI_TIMEOUT_MS && ms - chain.held_ms >= SOUNDSINTH_LIVE_MIDI_TIMEOUT_MS;
    if (!loading && !silent) return;
    debug_logf("live: output - %s\n", loading ? "track from bus" : "silence");
    if (has_track(chain)) teardown_engine(chain);
    live::session_end();
}

// Вход в живой режим, когда пошёл поток.
void try_enter_live(AudioChain& chain) {
    uint32_t ms = platform::mono_ms();
    live::scan_stream_before_session(ms);
    if (!live::stream_detected()) return;
    // Идёт загрузка - вход запрещён, и сносить движок нельзя: собрать его
    // обратно всё равно не дадут, а трек уже не вернётся. Ждём следующего
    // прохода; счётчик событий снимается, чтобы порог брался заново.
    if (state::g_load_in_progress.load(std::memory_order_acquire)) {
        live::session_end();
        return;
    }
    // Список страниц памяти трека пересобирает begin(), а выделяет из неё
    // догрузка другого ядра: сначала просьба, и только по подтверждению
    // Core1 - снос движка и вход.
    if (!live::track_memory_granted()) {
        live::track_memory_request();
        return;
    }
    debug_log("live: MIDI stream started\n");
    // Снос и сборка - одним проходом: задачи звука не снимаются, а
    // паркуются, ждать освобождения их стеков больше нечего.
    if (has_track(chain)) {
        teardown_engine(chain);
        ms = platform::mono_ms(); // затухание сноса заняло время
    }
    if (!build_live_engine(chain, ms)) live::session_end();
}

// Живой режим за проход задачи: вход по потоку, заказы сэмплов и выход по
// тишине. Трек из файла и живой поток - разные приложения: пошёл поток -
// файловое воспроизведение сносится, началась загрузка с шины - сносится
// живое.
void poll_live(AudioChain& chain) {
    // Под потоком живой MIDI стоит целиком, до его конца: процессор - плееру.
    if (chain.track == Track::Stream && !s_stream.live_back) return;
    if (live::session_active()) {
        serve_live_session(chain);
    } else {
        try_enter_live(chain);
    }
}

// Трек-поток: источником шины встаёт он сам, движок и секвенсор не нужны.
// Лимитер и насыщение выключены, как у трекерных форматов.
void build_stream(AudioChain& chain, soundsinth::audio::StreamTrack* track) {
    s_stream = StreamState{};
    state::g_stream_starved.store(false, std::memory_order_relaxed);
    s_stream.track             = track;
    s_stream.source.render_add = &stream_render_add;
    s_stream.built_us          = platform::mono_us();
    s_stream.busy_us           = state::g_render_busy_us.load(std::memory_order_relaxed);
    chain.track                = Track::Stream;
    uint64_t acc               = 0;
    uint64_t hit               = 0;
    hal::flash_cache_take(acc, hit); // итог трека - с нуля
    // Живые чипы под потоком стоят: нужные журналу VGM плеер заводит свои.
    providers_on(false);
    chain.mix->start_track();
    chain.mix->add_source(&s_stream.source);
    set_levels(chain, false, false, true);
    start_render(chain);
    debug_logf("app_task: stream track ready, t=%" PRIu32 " ms\n", platform::mono_ms());
}

// Перемотка на seek кадров ждёт, пока рендер уйдёт в тишину: до этого он
// может быть внутри вызова источника, и перематывать под ним нельзя. Счётчик
// тихих проходов - доказательство, что источники он уже не трогает. true -
// можно перематывать; после этого - seek_done().
bool seek_due(AudioChain& chain, uint32_t seek) {
    SeekWait& w = chain.seek;
    if (seek == 0) {
        w = SeekWait{};
        return false;
    }
    const uint32_t silent = chain.mix->silent_renders();
    if (!w.seen) {
        w.mark = silent;
        w.seen = true;
        return false;
    }
    if (silent == w.mark) {
        ++w.waits;
        return false;
    }
    return true;
}

// Гасится ровно взятое: нажатие, пришедшее во время прокрутки, останется и
// уйдёт следующим проходом.
void seek_done(AudioChain& chain, uint32_t seek) {
    state::g_seek_frames.fetch_sub(seek, std::memory_order_acq_rel);
    chain.seek = SeekWait{};
}

// Кадр, до которого перематывать с кадра from: дальше конца трека некуда.
uint32_t seek_target(uint32_t from, uint32_t seek) {
    const uint32_t end = state::g_track_end_frame.load(std::memory_order_relaxed);
    const uint32_t to  = from + seek;
    return end != 0 && (to > end || to < from) ? end : to;
}

// Транспорт с другого ядра - микшеру. Доигравший гаснет затуханием (тишина
// в прерывании выбросила бы затухший буфер) и без паузы: при неизвестной
// длительности её снятие выпустит второй проход. Возврат - кадры перемотки
// или 0.
uint32_t apply_transport(AudioChain& chain) {
    const uint32_t seek = state::g_seek_frames.load(std::memory_order_relaxed);
    if (state::g_playback_finished.load(std::memory_order_relaxed)) {
        chain.mix->finish();
    } else {
        chain.mix->set_paused(state::g_playback_paused.load(std::memory_order_relaxed) || seek != 0);
    }
    chain.mix->set_muted(state::g_muted.load(std::memory_order_relaxed));
    return seek_due(chain, seek) ? seek : 0;
}

// Состояние трека-потока для другого ядра: позиция и конец.
void publish_stream_state() {
    state::g_playback_frames.store(s_stream.frames, std::memory_order_relaxed);
    // Кадра конца нет - трек кончается с потоком.
    if (s_stream.ended && state::g_track_end_frame.load(std::memory_order_relaxed) == 0) {
        state::g_song_ended.store(true, std::memory_order_relaxed);
    }
}

// Поток кончился, а трек стоит до сноса (последний файл, повтор "один
// раз"): живые чипы и MIDI - как в настройках. Накопленное в кольце записей
// в порт A AY за трек - не поток MIDI, сеанс начинается с чистого.
void return_live_after_stream() {
    if (!s_stream.ended || s_stream.live_back) return;
    s_stream.live_back = true;
    providers_on(true);
    live::session_reset();
    debug_log("track: the stream ended, live chips and MIDI are back\n");
}

// Сборка движка поверх готового трека (новое поколение, движка нет).
void build_engine_if_ready(AudioChain& chain) {
    const uint32_t gen = state::g_song_generation.load(std::memory_order_acquire);
    if (gen == chain.seen_generation || has_track(chain)) return;
    if (!state::try_mark_engine_alive()) return; // идёт загрузка

    // Песню этого поколения бросил сброс клиента или переписала загрузка,
    // закончившаяся отказом: собирать нечего до следующего поколения.
    if (gen == state::g_stale_generation.load(std::memory_order_relaxed)) {
        state::g_engine_alive.store(false, std::memory_order_release);
        chain.seen_generation = gen;
        debug_log("app_task: track generation dropped by reset or load, engine not built\n");
        return;
    }
    chain.seen_generation = gen;
    begin_build(chain);
    state::g_engine_generation.store(gen, std::memory_order_relaxed);
    if (soundsinth::audio::StreamTrack* const stream = state::g_stream.load(std::memory_order_relaxed); stream != nullptr) {
        build_stream(chain, stream);
        return;
    }
    make_engine(chain, nullptr, nullptr);
    // Лимитер и мягкое насыщение включает формат трека.
    set_levels(chain, state::g_song.limiter_enabled, state::g_song.soft_clip_enabled, true);
    if (const bool output_started = start_render(chain); output_started) {
        debug_log("app_task: first track ready, audio out created+started\n");
    } else {
        debug_logf("app_task: next track ready, t=%" PRIu32 " ms\n", platform::mono_ms());
    }
}

// Уровень сброса голосов: 0 - не режем, 1..3 - насколько просела полифония
// против потолка. Держится kCullHoldMs после последнего сброса.
constexpr uint32_t kCullHoldMs       = 2000;
constexpr uint32_t kCullLevel1Voices = SOUNDSINTH_MAX_VOICES * 3u / 4u; // не меньше - уровень 1
constexpr uint32_t kCullLevel2Voices = SOUNDSINTH_MAX_VOICES / 2u;      // не меньше - уровень 2

uint32_t cull_level(CullIndicator& ind, const soundsinth::engine::TrackerEngine& engine, uint32_t ms) {
    const uint32_t culled = engine.voices_culled();
    if (culled > ind.last_culled) {
        ind.last_cull_ms = ms;
        ind.ever_culled  = true;
    }
    // Новый трек обнуляет счётчик движка, базу тоже.
    ind.last_culled = culled;

    if (!ind.ever_culled || (ms - ind.last_cull_ms) >= kCullHoldMs) return 0;
    const uint32_t budget = engine.voice_budget();
    if (budget >= kCullLevel1Voices) return 1;
    if (budget >= kCullLevel2Voices) return 2;
    return state::kVoiceCullLevelMax;
}

// Состояние воспроизведения для другого ядра: позиция, уровень сброса
// голосов, конец песни.
void publish_playback_state(AudioChain& chain) {
    const soundsinth::engine::TrackerEngine& engine = *chain.engine;
    state::g_playback_frames.store(engine.elapsed_frames(), std::memory_order_relaxed);
    state::g_voice_cull_level.store(cull_level(chain.cull, engine, platform::mono_ms()), std::memory_order_relaxed);
    if (engine.song_ended()) state::g_song_ended.store(true, std::memory_order_relaxed);
}

// Перемотка трека на seek кадров, когда рендер ушёл в тишину. Прыжок -
// шине: кадр конца трека она считает своим счётчиком, а пропущенное мимо
// неё прошло.
void seek_track(AudioChain& chain, uint32_t seek) {
    uint32_t from = 0;
    uint32_t to   = 0;
    bool moved    = true;
    if (chain.track == Track::Stream) {
        soundsinth::audio::StreamTrack& t  = *s_stream.track;
        from                               = s_stream.frames;
        const uint32_t n                   = t.skip(t.self, seek_target(from, seek) - from);
        s_stream.frames                   += n;
        chain.mix->skip_frames(n);
        to = s_stream.frames;
    } else {
        // Дальше конца трека прыгать некуда: там уже второй проход песни, и
        // прогон тиков туда только тратит время на то, что не прозвучит.
        from  = chain.engine->elapsed_frames();
        moved = chain.engine->seek_to_frame(seek_target(from, seek));
        to    = chain.engine->elapsed_frames();
        if (moved) chain.mix->skip_frames(to - from);
    }
    debug_logf("seek: %" PRIu32 " -> %" PRIu32 " frame%s, waited for silence %" PRIu32 " pass%s\n", from, to, moved ? "" : " (refused)", chain.seek.waits,
               chain.seek.waits == 1u ? "" : "es");
    seek_done(chain, seek);
}

} // namespace

bool add_sound_provider(const SoundProvider& p) {
    for (const SoundProvider*& slot : s_providers) {
        if (slot == nullptr) {
            slot = &p;
            return true;
        }
    }
    return false;
}

void audio_chain_task([[maybe_unused]] void* user) {
    debug_log("app_task: entered\n");

    AudioChain chain;
    chain.pool = new (s_pool_storage) BufferPool();
    debug_log("app_task: BufferPool ready\n");

    soundsinth::audio::MixBus& mix = *new (s_mix_storage) soundsinth::audio::MixBus();
    chain.mix                      = &mix;
    // Источники поставщиков звука - один раз на всю работу.
    for (const SoundProvider* p : s_providers) {
        if (p != nullptr) p->attach(mix);
    }
    // Живые источники поставщиков - в задаче у вывода, приоритетом выше
    // рендера. Индикатор их не видит: он для плеера, а плеер живых чипов не
    // играет.
    chain.pool->start_live_mix(
        [](void* ctx, int16_t* buf, uint32_t n) {
            // Под генератором живые стоят: буфер у вывода целиком его, а
            // частота вывода может быть не 44100. После генератора живые
            // источники привязывают такты к часам шины заново, как после
            // простоя рендера.
            if (!test_tone_on()) static_cast<soundsinth::audio::MixBus*>(ctx)->mix_live(buf, n);
        },
        &mix);
    mix.set_meter(&s_meter);
    log_spectrum_cost();
    debug_log("app_task: MixBus ready, waiting for first track\n");

    for (;;) {
        util::single_writer_add(state::g_app_task_loops, 1u);
        hal::flash_cache_poll();
        // Просьба гасится и без движка: иначе снесла бы собранный позже.
        const bool teardown = state::g_teardown_requested.exchange(false, std::memory_order_acq_rel);
        if (teardown && has_track(chain)) {
            teardown_engine(chain);
            live::session_reset(); // сброс с шины гасит и живое
        } else {
            if (teardown) live::session_reset(); // трека нет: поток до сброса забыт
            // Поток слушается и под играющий трек: пошёл живой MIDI - трек
            // сносится. Сборка трека с шины - только пока живого нет.
            if (!live::session_active()) build_engine_if_ready(chain);
            poll_live(chain);
        }
        // AUTO VOLUME клиент сменил на ходу - уровни трека заново.
        if (has_track(chain) && chain.file_track && state::g_user_volume.load(std::memory_order_relaxed) != chain.user_seen) apply_levels(chain);
        const uint32_t meter_wait = publish_meters(platform::mono_ms());
        if (has_track(chain)) {
            if (chain.track == Track::Engine) {
                publish_playback_state(chain);
            } else {
                publish_stream_state();
                return_live_after_stream();
            }
            if (const uint32_t seek = apply_transport(chain); seek != 0) seek_track(chain, seek);
            chain.mix->set_track_gain(track_gain(chain));
#if SOUNDSINTH_AUDIO_DIAG >= 1
            log_underruns(chain.track == Track::Engine ? chain.engine->active_voice_count() : 0u, chain.pool->live_mix_missed());
#endif
#if SOUNDSINTH_AUDIO_DIAG == 2
            if (chain.track == Track::Engine) log_diag(chain);
#endif
        }
        const bool extra = providers_active() || test_tone_on();
        // Частота вывода - за генератором: он считает сигнал под неё. Выключен -
        // снова 44100.
        if (chain.out_started) hal::audio_out_set_rate(test_tone_rate());
        // Заведённый остаётся до трека: эффекты идут подряд, заводить на каждый
        // накладно.
        if (chain.track == Track::None && extra) idle_render_start(chain);
        // Приглушение: источники без трека смолкают так же, как с треком.
        if (chain.track == Track::Idle) {
            chain.mix->set_muted(state::g_muted.load(std::memory_order_relaxed));
#if SOUNDSINTH_AUDIO_DIAG >= 1
            log_underruns(0, chain.pool->live_mix_missed());
#endif
        }
        const bool brisk     = live::session_active() || !has_track(chain);
        const uint32_t pause = brisk ? kPollBriskMs : kPollIdleMs;
        platform::os_task_delay_ms(meter_wait < pause ? meter_wait : pause);
    }
}

} // namespace player::audio
