// SPDX-License-Identifier: MIT
// Эмуляция General Sound: порты GS на шине, приём модуля в
// PSRAM, разбор общим загрузчиком трека.

#include "machine/gs/gs_bridge.h"

#include <atomic>
#include <cinttypes>
#include <cstring>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/memory.h"
#include "platform/mono_time.h"

#include "core/audio/mixbus.h"
#include "core/memory/psram_store.h"
#include "core/model/song.h"

#include "devices/gs/gs_device.h"
#include "devices/hal/z80_ports.h"

#include "player/player.h"
#include "player/status.h"

#include "machine/config/config_service.h"
#include "machine/gs/fx_player.h"
#include "machine/gs/gs_bridge_state.h"
#include "machine/gs/midi_sched.h"
#include "machine/gs/rx_layout.h"
#include "machine/hal/host_link.h"

namespace machine::gs {

namespace bridge {

devices::gs::GsDevice s_dev;
RxRing s_rx;
Memory s_mem;
MidiSched s_midi;
Parse s_parse;
RxLayout s_lay;
Stats s_stats;
FxRx s_fxrx;
BusQueue s_busq;

} // namespace bridge

using namespace bridge;

namespace {

// Родные порты GS.
constexpr uint8_t kPortGsCom = 0xbbu; // запись - команда, чтение - состояние
constexpr uint8_t kPortGsDat = 0xb3u; // данные в обе стороны

util::ServiceFn s_serve = nullptr;

// Где сейчас играет, для ответа карты: из общего состояния, которое
// наполняет наблюдатель тиков движка; своего доступа к трекеру у моста нет.
// Строка шире шести бит ответу не нужна: у MOD в паттерне 64.
constexpr uint8_t kModRowMask = 0x3fu;
SOUNDSINTH_ALWAYS_INLINE void engine_position(uint8_t& order, uint8_t& row) {
    order = static_cast<uint8_t>(player::telemetry().order_pos.load(std::memory_order_relaxed) & 0xffu);
    row   = static_cast<uint8_t>(player::telemetry().row_pos.load(std::memory_order_relaxed) & kModRowMask);
}

} // namespace

uint8_t* bridge::gs_buffer() {
    return soundsinth::memory::psram_block_ptr(player::track_memory().psram, s_mem.rx);
}

namespace {

uint8_t* fx_area() {
    return soundsinth::memory::psram_block_ptr(player::track_memory().psram, s_mem.fx);
}

// bridge_init был: порты GS наши. Без него (GS=0) мост на шину не
// отвечает - порты бывают у настоящего GS, NeoGS или divIDE.
bool s_attached = false;

// Бросить принятое просьбой: #F3 приходит и из serve_bus посреди разбора
// модуля, а обнулённый s_rx.len сломал бы чтение. Просьбу (снимок головы
// кольца) применяет apply_drop; байты после снимка - новый поток.
SOUNDSINTH_ALWAYS_INLINE void abandon_receive() {
    s_rx.drop_head = s_rx.head;
    s_rx.drop_req  = true;
    // Разбор брошен вместе с принятым: снять его удержание здесь, иначе не
    // снимет никто и плеер останется придержанным навсегда.
    if (s_parse.load_pending) s_dev.hold_parse_done();
    s_parse.load_pending = false;
    // Приёмный буфер вот-вот перестанет быть модулем: снять его как
    // источник паттернов, иначе резидент отдал бы мусор.
    s_dev.set_module_image(nullptr, 0);
}

// Основной поток, как и abandon_receive.
void apply_drop() {
    if (!s_rx.drop_req) return;
    s_rx.drop_req = false;
    s_rx.tail     = s_rx.drop_head;
    s_rx.len      = 0;
    s_rx.overflow = false;
    s_lay.reset();
    s_stats.module_started = false; // поток начат заново: счёт приёма - с его первого байта
}

// --- События автомата ---

// Попросить область GS. Здесь, а не на сбросе и не на любой записи в порт:
// плеер щупает порты, чтобы понять, есть ли GS, и это не должно ничего
// выделять и снимать играющий трек. Память просится на команде загрузки -
// модуля или сэмпла, - после которой пойдут байты. stream - поток модуля
// или .mid: ему нужен ещё и приём.
void want_receive_buffer(bool stream) {
    s_mem.wanted = true;
    if (stream) s_mem.rx_wanted = true;
    if (!s_mem.fx.valid() || (stream && !s_mem.rx.valid())) {
        // Плеер придерживается битом занятости: снять движок и пересобрать
        // список страниц - не мгновенно, а кольцо приёма 4 КБ, начало модуля
        // терять нельзя.
        s_dev.hold_reserve_begin();
        s_mem.reserve_hold = true;
    }
}

// Начат поток модуля или файла .mid; поток сэмпла эффекта сюда не идёт.
void on_stream_begin() {
    s_parse.streams_begun       = s_parse.streams_begun + 1u;
    s_rx.full_at_begin          = s_rx.full;
    s_stats.writes_dat_at_begin = s_stats.writes_dat;
    want_receive_buffer(true);
    abandon_receive();
    // Пауза - состояние прежнего трека. Останется взведённой - новый
    // зазвучит в тишину, и причины на экране видно не будет.
    player::set_paused(false);
}

// Эффекты: событие приходит и с кода команды, и с её хвоста (прямой запуск
// #88-#9B досылает ноту и громкость уже в регистр данных).
void apply_fx_event(devices::gs::Event ev) {
    switch (ev) {
        case devices::gs::Event::FxPlay:
            fx_player().request_start(s_dev.fx_start());
            break;
        case devices::gs::Event::FxStop:
            fx_player().request_stop(s_dev.fx_stop_mask());
            break;
        case devices::gs::Event::FxSetNote:
            fx_player().request_note(s_dev.fx_start().channel, s_dev.fx_start().note);
            break;
        case devices::gs::Event::FxSetVolume:
            fx_player().request_volume(s_dev.fx_start().channel, s_dev.fx_start().volume);
            break;
        default:
            break;
    }
}

void SOUNDSINTH_HOT_PATH(on_stream_byte)(uint8_t b) {
    if (s_fxrx.handle != 0) {
        const uint32_t fx_head = s_fxrx.head;
        const uint32_t fx_next = (fx_head + 1u) & kFxRingMask;
        if (fx_next == s_fxrx.tail) {
            // Потерянный байт сдвигает хвост сэмпла: такой сэмпл не заводится.
            s_fxrx.torn = true;
            return;
        }
        s_fxrx.ring[fx_head] = b;
        s_fxrx.head          = fx_next;
        s_fxrx.received      = s_fxrx.received + 1u;
        return;
    }
    const uint32_t head = s_rx.head;
    const uint32_t next = (head + 1u) & kRingMask;
    if (next == s_rx.tail) { // кольцо полно, байт теряется
        s_rx.full = s_rx.full + 1u;
        return;
    }
    s_rx.ring[head] = b;
    s_rx.head       = next;
}

// Память GS берётся по первой загрузке (#30, #38), а не по опросу портов:
// опознание карты не снимает трек. Возвращается при запуске трека через
// протокол платы. Первый резерв пересобирает блок трека, поэтому сначала
// снимается движок, а плеер придержан битом занятости; приём под следующий
// модуль - из свободных страниц.

} // namespace

// Принятый модуль больше не нужен: прежний трек снят или память ушла.
void bridge::drop_live() {
    if (!s_mem.live.valid()) return;
    s_dev.set_module_image(nullptr, 0);
    soundsinth::memory::psram_drop_kept(player::track_memory().psram, s_mem.live);
}

namespace {

void release_player_hold();

// Снять запрет, если взят: загрузка трека окончена.
void unlock_engine_build() {
    if (!s_mem.engine_build_locked) return;
    s_mem.engine_build_locked = false;
    player::image_release();
}

// Трек снимается ради памяти GS: пока движок жив - просьба о сносе и false
// (следующий опрос); снят - запрет сборки и прежний модуль GS не нужен.
bool stop_track_for_gs() {
    if (!player::image_hold_try()) return false;
    lock_engine_build();
    drop_live();
    return true;
}

// Резерва не будет: просьба памяти снимается, плеер отпускается, запрет
// сборки движка - тоже. Иначе плеер висит на бите занятости, а движок и
// живой MIDI стоят до загрузки трека с хоста; модуль потока отвергается
// на его конце.
SOUNDSINTH_NOINLINE void give_up_reserve() {
    s_mem.wanted    = false;
    s_mem.rx_wanted = false;
    if (s_mem.reserve_hold) release_player_hold();
    unlock_engine_build();
}

// Отказ в резерве. true - первый: его печатают, дальше опрос на каждом
// витке Core1 идёт молча.
SOUNDSINTH_NOINLINE bool refuse() {
    give_up_reserve();
    if (s_mem.refused) return false;
    s_mem.refused = true;
    return true;
}

// Во флеше: нужен раз на сеанс GS, а опрос в SRAM проверяет флаги сам.
SOUNDSINTH_NOINLINE bool try_reserve_receive_buffer() {
    // Распределять нечего даже без трека: отказ один раз и внятный, трек
    // играет дальше.
    soundsinth::memory::PsramStore& psram = player::track_memory().psram;
    if (soundsinth::memory::psram_unkept_bytes(psram) < kFxAreaBytes + kRxBytes) {
        if (refuse()) {
            debug_logf("gs: %" PRIu32 " B of PSRAM left for tracks, less than the receive buffer %" PRIu32 " B, no module can be received\n",
                       soundsinth::memory::psram_unkept_bytes(psram), kFxAreaBytes + kRxBytes);
        }
        return false;
    }
    // Пока движок жив - просьба о сносе и следующий опрос; байты копятся в
    // кольце в SRAM, в PSRAM не пишется ни одного.
    if (!stop_track_for_gs()) return false;
    s_mem.fx = soundsinth::memory::psram_take_kept(psram, kFxAreaBytes);
    if (!s_mem.rx.valid()) s_mem.rx = soundsinth::memory::psram_take_kept(psram, kRxBytes);
    if (!s_mem.fx.valid() || !s_mem.rx.valid()) {
        soundsinth::memory::psram_drop_kept(psram, s_mem.fx);
        soundsinth::memory::psram_drop_kept(psram, s_mem.rx);
        if (refuse()) debug_log("gs: receive buffer NOT taken - no run of pages or the keep list is full\n");
        return false;
    }
    // Область эффектов - звуку, до отпускания плеера: запуск сэмпла придёт
    // только после него.
    fx_player().attach(fx_area(), &s_fxrx.ready);
    debug_logf("gs: memory taken, effects at page %u, receive at page %u\n", static_cast<unsigned>(s_mem.fx.first), static_cast<unsigned>(s_mem.rx.first));
    return true;
}

// Приём под следующий поток: свободные страницы под играющим модулем, а
// подряд их нет - снос трека, как у первого резерва.
SOUNDSINTH_NOINLINE bool take_rx_block() {
    soundsinth::memory::PsramStore& psram = player::track_memory().psram;
    s_mem.rx                              = soundsinth::memory::psram_take_kept_from_free(psram, kRxBytes);
    if (s_mem.rx.valid()) return true;
    if (!stop_track_for_gs()) return false;
    s_mem.rx = soundsinth::memory::psram_take_kept(psram, kRxBytes);
    if (s_mem.rx.valid()) return true;
    if (refuse()) debug_log("gs: receive block NOT taken - no run of pages or the keep list is full\n");
    return false;
}

// Принятые байты сэмплов - выбросить. Готовность - последней: поток, видящий
// ready, видит и остальное.
void fx_forget_bytes() {
    s_fxrx.handle = 0;
    s_fxrx.alloc  = 0;
    s_fxrx.write  = 0;
    s_fxrx.tail   = s_fxrx.head;
    s_fxrx.ready.store(0, std::memory_order_release);
}

// Автомат сброшен (команда сброса или сброс машины).
void card_reset() {
    // Голоса эффектов - первым делом: место сэмплов отдаётся с нуля, и играющий
    // голос читал бы байты следующего сэмпла.
    fx_player().request_stop(devices::gs::kFxChannelMask);
    // Таблицу сэмплов автомат уже очистил - выбросить и байты.
    fx_forget_bytes();
    s_parse.resets = s_parse.resets + 1u;
    abandon_receive(); // принятое не нужно
    // Модуль сброшенной карты не играет и #31 его не поднимет: карта
    // сбрасывается, как настоящая. Пауза - только своему треку: у трека
    // платы она остаётся.
    if (s_parse.module_ready) {
        s_parse.module_ready = false;
        player::set_paused(false);
        player::forget_built_track();
    }
}

// --- Порты ---

SOUNDSINTH_ALWAYS_INLINE uint8_t busq_bits() {
    return static_cast<uint8_t>((s_busq.cmd_in != s_busq.cmd_out ? devices::gs::kCommandBit : 0u) |
                                (s_busq.dat_in != s_busq.dat_out ? devices::gs::kDataBit : 0u));
}
// Клетка порта состояния: состояние автомата и разряды неразобранных записей.
SOUNDSINTH_ALWAYS_INLINE uint8_t status_cell(uint8_t status) {
    return static_cast<uint8_t>(status | busq_bits());
}
// Запись очереди - в регистр команд, а не данных.
SOUNDSINTH_ALWAYS_INLINE bool is_command(uint16_t entry) {
    return (entry & kBusCommand) != 0;
}

// Оба порта отвечают из таблицы, которую читает DMA: байт уходит на шину
// раньше, чем обработчик узнает о чтении. Данные - раньше состояния: драйвер,
// ждущий бит данных, читает GSDAT сразу. Обработчик порта посреди публикации
// меняет pub_seq - тогда публикация повторяется.
inline void SOUNDSINTH_HOT_PATH(publish)() {
    uint32_t seq = 0;
    do {
        seq                  = s_busq.pub_seq;
        const uint8_t status = s_dev.read_status();
        const uint8_t data   = s_dev.peek_data();
        s_busq.status_out    = status;
        devices::hal::z80_port_set_read(kPortGsDat, data);
        devices::hal::z80_port_set_read(kPortGsCom, status_cell(status));
    } while (seq != s_busq.pub_seq);
}

// Из обработчика записи порта. Разряд в клетке состояния нужен к первому
// чтению состояния после OUT.
SOUNDSINTH_ALWAYS_INLINE void busq_push(uint16_t entry) {
    const uint32_t head = s_busq.head;
    if (head - s_busq.tail >= kBusQueueLen) {
        ++s_busq.lost;
        return;
    }
    s_busq.entries[head & (kBusQueueLen - 1u)] = entry;
    s_busq.head                                = head + 1u;
    if (is_command(entry)) {
        s_busq.cmd_in = s_busq.cmd_in + 1u;
    } else {
        s_busq.dat_in = s_busq.dat_in + 1u;
    }
    s_busq.pub_seq = s_busq.pub_seq + 1u;
    devices::hal::z80_port_set_read(kPortGsCom, status_cell(s_busq.status_out));
}

void SOUNDSINTH_HOT_PATH(gs_com_write)(uint8_t, uint8_t data) {
    busq_push(static_cast<uint16_t>(kBusCommand | data));
    ++s_stats.writes_cmd;
}

// Поток сэмпла брошен без конца (лёгкий сброс, новый поток): следующий
// сэмпл ляжет за принятыми байтами, а не на их место.
void fx_stream_abandon() {
    if (s_fxrx.handle == 0) return;
    s_fxrx.handle = 0;
    s_fxrx.alloc  = s_fxrx.at + s_fxrx.received;
}

// Конец потока сэмпла. Длину считает мост, автомат байтов не считает;
// удержания у сэмпла нет. Место - на все принятые байты, даже у негодного
// сэмпла: перенос в PSRAM пишет их подряд, иначе следующий сэмпл лёг бы со
// сдвигом.
void fx_stream_end() {
    const uint32_t len = s_fxrx.received;
    const bool ok      = !s_fxrx.torn && len != 0 && s_fxrx.at + len <= kFxAreaBytes;
    s_dev.set_fx_length(s_fxrx.handle, s_fxrx.at, ok ? len : 0u);
    s_fxrx.alloc = s_fxrx.at + len;
    if (ok) {
        ++s_fxrx.loaded;
    } else {
        ++s_fxrx.lost;
    }
    s_fxrx.handle = 0;
}

// Конец потока модуля или файла .mid: разбор - в основном потоке.
void module_stream_end() {
    if (!s_mem.rx.valid() && !s_mem.rx_wanted) {
        // Резерва не было: разбирать нечего, плеер получает отказ.
        s_parse.midi_stream  = false;
        s_parse.module_ready = false;
        ++s_stats.module_fails;
        release_parse_hold();
        return;
    }
    if (s_parse.midi_stream) {
        s_parse.midi_stream  = false;
        s_parse.midi_pending = true;
        return;
    }
    s_parse.module_ready = false;
    s_parse.load_pending = true;
}

// Телеметрия залитому резиденту: позиция, ноты и громкости каналов от
// наблюдателя тиков движка. Блок читает выдача #EE/#EF внутри
// write_command, поэтому собирается перед каждой командой, а не на каждом
// обороте Core1.
void publish_telemetry(uint8_t order, uint8_t row) {
    uint8_t notes[player::kTelemetryChannels];
    uint8_t levels[player::kTelemetryChannels];
    for (uint8_t c = 0; c < player::kTelemetryChannels; ++c) {
        notes[c]  = player::telemetry().channel_note[c].load(std::memory_order_relaxed);
        levels[c] = player::telemetry().channel_volume[c].load(std::memory_order_relaxed);
    }
    s_dev.set_telemetry(order, row, notes, levels, player::telemetry().speed.load(std::memory_order_relaxed), s_parse.module_ready);
}

// Команда из очереди, основной поток.
void on_bus_command(uint8_t data) {
    // Где сейчас играет, для #60/#61/#62.
    uint8_t order = 0;
    uint8_t row   = 0;
    engine_position(order, row);
    s_dev.set_position(order, row);
    publish_telemetry(order, row);
    switch (const devices::gs::Event ev = s_dev.write_command(data); ev) {
        case devices::gs::Event::StreamBegin:
            fx_stream_abandon();
            // Модуль и сэмпл различает только вид потока. Сэмпл приёмный буфер не
            // занимает: иначе он снимал бы играющий модуль.
            if (s_dev.stream() == devices::gs::Stream::Module || s_dev.stream() == devices::gs::Stream::Midi) {
                // Файл .mid принимается тем же путём, что и модуль: это
                // файл, и ложится он в тот же буфер. Разница - в разборе.
                s_parse.midi_stream = s_dev.stream() == devices::gs::Stream::Midi;
                on_stream_begin();
            } else {
                // Сэмплы ложатся в область подряд: начало нового - конец предыдущего.
                s_fxrx.handle   = s_dev.fx_loading();
                s_fxrx.at       = s_fxrx.alloc;
                s_fxrx.received = 0;
                s_fxrx.torn     = false;
                want_receive_buffer(false);
            }
            break;
        case devices::gs::Event::StreamEnd:
            if (s_fxrx.handle != 0) {
                fx_stream_end();
            } else {
                module_stream_end();
            }
            break;
        case devices::gs::Event::Reset:
            card_reset();
            break;
        case devices::gs::Event::Play:
            // Через ту же точку, что трек с карты: смена поколения песни.
            // Пауза снимается здесь же, но только у своего модуля: флаг
            // общий с треком платы, и #31 при опознании карты снял бы его
            // паузу.
            if (s_parse.module_ready) {
                player::restart_endless(s_dev.play_position());
                s_parse.module_started = true;
            }
            break;
        case devices::gs::Event::Stop:
            // #32: модуль GS играет до этой команды. Только при своём модуле: плеер шлёт
            // #32 и при опознании карты, а флаг паузы общий с треком платы.
            if (s_parse.module_ready) player::set_paused(true);
            break;
        case devices::gs::Event::Resume:
            // Ни разу не запущенный модуль #33 запускает с начала, как карта.
            if (s_parse.module_ready && !s_parse.module_started) {
                player::restart_endless(0);
                s_parse.module_started = true;
            } else if (s_parse.module_ready) {
                player::set_paused(false);
            }
            break;
        default:
            apply_fx_event(ev); // эффекты; прочее он пропускает
            break;
    }
}

// Запись в регистр данных из очереди, основной поток.
void on_bus_data(uint8_t data) {
    if (s_dev.write_data(data)) {
        on_stream_byte(data);
    }
    // Хвост прямого запуска созревает здесь: у записи в регистр данных
    // своего возврата под событие нет, автомат его откладывает.
    apply_fx_event(s_dev.take_event());
}

// Запись разобрана или отменена: снять её разряд и убрать из очереди.
void busq_retire(uint32_t tail, uint16_t entry) {
    if (is_command(entry)) {
        s_busq.cmd_out = s_busq.cmd_out + 1u;
    } else {
        s_busq.dat_out = s_busq.dat_out + 1u;
    }
    s_busq.tail = tail + 1u;
}

// Разбор очереди, основной поток; хвост двигается после разбора записи.
SOUNDSINTH_NOINLINE void drain_bus_queue() {
    while (s_busq.tail != s_busq.head) {
        const uint32_t tail  = s_busq.tail;
        const uint16_t entry = s_busq.entries[tail & (kBusQueueLen - 1u)];
        if (is_command(entry)) {
            on_bus_command(static_cast<uint8_t>(entry));
        } else {
            on_bus_data(static_cast<uint8_t>(entry));
        }
        busq_retire(tail, entry);
    }
    publish();
}

// Сброс машины: записи, не дошедшие до разбора, отменяются.
void drop_bus_queue() {
    while (s_busq.tail != s_busq.head) {
        const uint32_t tail = s_busq.tail;
        busq_retire(tail, s_busq.entries[tail & (kBusQueueLen - 1u)]);
    }
}

} // namespace

// Обслуживание посреди долгой работы основного потока. Записи в порты
// разбираются здесь же: сброс карты посреди разбора модуля отменяет его
// итог.
void bridge::serve_bus() {
    s_serve(nullptr);
    if (s_busq.tail != s_busq.head) drain_bus_queue();
}

namespace {

void SOUNDSINTH_HOT_PATH(gs_dat_write)(uint8_t, uint8_t data) {
    ++s_stats.writes_dat;
    // Поток - мимо очереди, только пока она пуста: иначе байт обогнал бы
    // запись, пришедшую раньше него.
    if (s_busq.head == s_busq.tail && s_dev.stream_byte(data)) {
        on_stream_byte(data);
        return;
    }
    busq_push(data);
}

// Чтение GSDAT состоялось: продвинуть указатель и зарядить следующий
// байт.
//
// Запись следующей команды вытесняет этот обработчик. Пока она в очереди,
// ответ прежней команды не двигается: его сменит разбор.
void SOUNDSINTH_HOT_PATH(gs_dat_read_done)(uint8_t) {
    ++s_stats.reads_dat;
    if (s_busq.head != s_busq.tail) return;
    s_busq.pub_seq = s_busq.pub_seq + 1u;
    s_dev.read_data(); // продвигает указатель ответа
    publish();
}

// --- Разбор накопленного, основной поток ---

// Байты сэмплов из кольца в область эффектов. Границы сэмплов здесь не
// нужны: они ложатся подряд, и смещение каждого разбор команды посчитал тем
// же сложением. Курсор растёт и на байтах, которым места нет, иначе после
// переполнения следующий сэмпл лёг бы со сдвигом.
void SOUNDSINTH_HOT_PATH(drain_fx_ring)() {
    uint32_t tail       = s_fxrx.tail;
    const uint32_t head = s_fxrx.head;
    uint32_t fill       = (head - tail) & kFxRingMask;
    if (fill == 0) return;
    uint8_t* const dst = fx_area();
    while (fill != 0) {
        const uint32_t to_end = kFxRingBytes - tail;
        const uint32_t run    = to_end < fill ? to_end : fill;
        if (s_fxrx.write < kFxAreaBytes) {
            const uint32_t room = kFxAreaBytes - s_fxrx.write;
            const uint32_t n    = room < run ? room : run;
            std::memcpy(dst + s_fxrx.write, s_fxrx.ring + tail, n);
            s_fxrx.written += n;
        }
        s_fxrx.write += run;
        tail          = (tail + run) & kFxRingMask;
        fill         -= run;
    }
    s_fxrx.tail = tail;

    s_fxrx.ready.store(s_fxrx.write < kFxAreaBytes ? s_fxrx.write : kFxAreaBytes, std::memory_order_release);
}

// Счёт приёма для журнала: начало модуля, наибольший промежуток между
// разборами кольца, пик заполнения.
SOUNDSINTH_ALWAYS_INLINE void note_drain(uint32_t fill, uint32_t now) {
    if (fill != 0) {
        if (!s_stats.module_started) {
            s_stats.module_started    = true;
            s_stats.ring_peak         = 0;
            s_stats.drain_gap_max_us  = 0;
            s_stats.pio_lost_at_start = hal::bus_lost_port_writes();
        } else if (now - s_stats.last_drain_us > s_stats.drain_gap_max_us) {
            s_stats.drain_gap_max_us = now - s_stats.last_drain_us;
        }
        if (fill > s_stats.ring_peak) s_stats.ring_peak = fill;
    }
    s_stats.last_drain_us = now;
}

} // namespace

// Во флеше: работа есть только при приёме, опрос в SRAM зовёт его по
// байтам в кольце, по сбросу и пока идёт приём.
SOUNDSINTH_NOINLINE void bridge::drain_ring() {
    apply_drop();
    // Приёма ещё нет - байты ждут в кольце, плеер придержан.
    if (!s_mem.rx.valid()) return;
    uint32_t tail       = s_rx.tail;
    const uint32_t head = s_rx.head;
    const uint32_t now  = platform::mono_us();
    const uint32_t fill = (head - tail) & kRingMask;
    note_drain(fill, now);
    // Перенос в PSRAM под звук отмечается как фоновая догрузка: заминки звука
    // в это время отличимы от битых сэмплов.
    if (fill != 0) player::set_background_loading(true);
    // Кусками memcpy, а не побайтно: без LTO побайтовый цикл перечитывает
    // s_rx.len и смещение на каждом байте (около 18 команд), это 270 мкс на
    // полное кольцо.
    uint8_t* const dst = gs_buffer();
    uint32_t left      = s_rx.len < kBufferBytes ? kBufferBytes - s_rx.len : 0u;
    if (left > fill) left = fill;
    while (left != 0) {
        if (!s_lay.decided() && s_rx.len >= RxLayout::kHeaderBytes) s_lay.decide(dst, !s_parse.midi_stream);
        // Кусок - до конца кольца и до конца отрезка раскладки.
        uint32_t room         = 0;
        const uint32_t at     = s_lay.place(s_rx.len, &room);
        const uint32_t to_end = kRingBytes - tail;
        uint32_t run          = to_end < left ? to_end : left;
        if (run > room) run = room;
        std::memcpy(dst + at, &s_rx.ring[tail], run);
        s_rx.len += run;
        tail      = (tail + run) & kRingMask;
        left     -= run;
    }
    // Буфер полон, а байты ещё есть: модуль не влез, остаток не нужен.
    if (tail != head) {
        s_rx.overflow = true;
        tail          = head;
    }
    s_rx.tail = tail;
    if (fill != 0) player::set_background_loading(false);
    apply_drop(); // сброс во время копирования: скопированное - старый поток
}

namespace {

// Плеер придержан битом занятости до резерва: отпустить. Во флеше: раз на
// резерв, и зовут её ещё give_up_reserve и сбросы - тоже из флеша.
SOUNDSINTH_NOINLINE void release_player_hold() {
    s_mem.reserve_hold = false;
    s_dev.hold_reserve_done();
    publish();
}

// Итог разбора модуля и .mid - раз на разбор, во флеше: из витка одна
// проверка.
SOUNDSINTH_NOINLINE void finish_pending() {
    if (s_parse.load_pending) {
        s_parse.load_pending = false;
        bridge::finish_module();
        publish();
    }
    if (s_parse.midi_pending) {
        s_parse.midi_pending = false;
        bridge::finish_midi();
        publish();
    }
}

} // namespace

// Удержание разбора у автомата одно на все потоки. Новый #D2, пришедший
// во время разбора, взвёл его для себя - снимет его разбор того потока.
void bridge::release_parse_hold() {
    if (!s_parse.load_pending && !s_parse.midi_pending) s_dev.hold_parse_done();
}

void bridge_init(util::ServiceFn serve) {
    s_serve = serve;
    s_dev.reset();
    s_dev.set_fx_end_source(fx_player().ended_seqs());

    devices::hal::z80_port_on_write(kPortGsCom, &gs_com_write);
    devices::hal::z80_port_on_write(kPortGsDat, &gs_dat_write);
    devices::hal::z80_port_on_read_done(kPortGsDat, &gs_dat_read_done);
    s_attached = true;
    publish();

    debug_log("gs: emulation attached at 0xbb (commands/status) and 0xb3 (data)\n");
}

void bridge_stop_effects() {
    fx_player().request_stop(devices::gs::kFxChannelMask);
}

// Из основного потока: обработчик порта мог бы вытеснить, но после сброса
// машины ПЗУ к портам GS не обращается.
void bridge_machine_reset() {
    if (!s_attached) return;
    drop_bus_queue();
    s_dev.reset();
    card_reset();
    publish();
}

void bridge_machine_reset_light() {
    if (!s_attached) return;
    drop_bus_queue();
    s_dev.abort_exchange();
    // Поток модуля или сэмпла оборван: принятое бросается, плеера больше нет.
    fx_stream_abandon();
    s_parse.midi_stream = false;
    abandon_receive();
    if (s_mem.reserve_hold) release_player_hold();
    publish();
}

void bridge_release_buffer() {
    // Просьба снимается в любом состоянии, и та, что ещё ждёт сноса движка:
    // иначе следующий опрос снёс бы движок трека платы и забрал его блоки
    // PSRAM. Принятое и незаконченное бросается: память
    // уходит треку. Модуль в памяти трека будет переписан загрузкой, #31
    // запускать нечего.
    abandon_receive();
    apply_drop();
    s_parse.module_ready = false;
    s_mem.wanted         = false;
    // Плеер ждал резерва, а его не будет: отпустить, иначе он встанет на
    // ожидании навсегда. Его модуль не примется (кольцо не разбирается без
    // резерва).
    if (s_mem.reserve_hold) release_player_hold();
    // Область возвращается треку - приёма больше нет. Запрет сборки движка
    // теперь держит загрузка трека (зовёт отсюда), она его и снимет: снять
    // его здесь - открыть сборку посреди её разбора.
    s_mem.engine_build_locked = false;
    s_mem.rx_wanted           = false;
    if (!s_mem.fx.valid()) return;
    drop_live();
    soundsinth::memory::psram_drop_kept(player::track_memory().psram, s_mem.rx);
    soundsinth::memory::psram_drop_kept(player::track_memory().psram, s_mem.fx);
    // Сэмплов эффектов больше нет - ни байтов, ни записей автомата, ни
    // открытого потока. Стоп, а не reset(): рендер идёт на другом ядре, и
    // заявки, ждущие байтов, снимает счётчик стопов.
    fx_player().request_stop(devices::gs::kFxChannelMask);
    fx_player().attach(nullptr);
    // Расписание MIDI жило в отданных страницах: порция по старой просьбе
    // #00 легла бы в чужую память.
    s_midi.begin(nullptr, 0, s_dev.midi_facts(), nullptr, nullptr);
    s_dev.fx_forget_all();
    fx_forget_bytes();
    debug_log("gs: receive buffer returned to the track\n");
}

void bridge_track_memory_taken() {
    s_parse.module_ready = false;
    // Трек модуля уходит вместе с памятью: его образ - тоже.
    drop_live();
    if (s_attached) publish();
}

uint16_t bridge_track_gain() {
    if ((player::track_song().quirks & soundsinth::model::kQuirkGsModule) == 0) return soundsinth::audio::kTrackGainUnity;
    return static_cast<uint16_t>(s_dev.module_volume() * soundsinth::audio::kTrackGainUnity / devices::gs::kModuleVolumeMax);
}

// В SRAM: цикл Core1 зовёт на каждом обороте, из флеша строка вытесняла бы из
// кэша XIP код звука.
bool SOUNDSINTH_HOT_PATH(bridge_track_memory_requested)() {
    return s_mem.wanted;
}

void SOUNDSINTH_HOT_PATH(bridge_poll)() {
    if (!s_attached) return;
    if (s_busq.tail != s_busq.head) drain_bus_queue();
    if (!s_mem.fx.valid() && (!s_mem.wanted || !try_reserve_receive_buffer())) return;
    if (s_mem.rx_wanted && !s_mem.rx.valid() && !take_rx_block()) return;
    if (s_mem.reserve_hold) release_player_hold();
    // Пока идёт приём - на каждом опросе: так меряется наибольший промежуток
    // между переносами.
    if (s_rx.head != s_rx.tail || s_rx.drop_req || s_stats.module_started) drain_ring();
    drain_fx_ring();
    // Громкости #2B и #3D едут с шины: звук сверяется с автоматом здесь.
    fx_player().set_fx_volume(s_dev.fx_volume_effective());
    if (s_parse.load_pending || s_parse.midi_pending) finish_pending();
    // Порция кадра готовится заранее и только когда прошлая забрана: иначе
    // следующий проход собрал бы порцию поверх не отданной и потерял до 51 байта
    // событий, в том числе note off.
    if (s_dev.midi_frame_wanted() && !s_dev.midi_frame_pending() && s_midi.ready()) {
        s_dev.clear_midi_frame_request();
        const uint16_t n = s_midi.next_frame();
        s_dev.set_midi_frame(s_midi.frame(), n);
    }
    // Запрет снимается по концу приёма, а не в разборе: у сэмпла эффекта
    // разбора нет. Взведённый запрет не пускает живой MIDI: тот видит "идёт
    // загрузка" и закрывает сеанс.
    if (s_mem.engine_build_locked && !s_parse.load_pending && !s_parse.midi_pending && s_fxrx.handle == 0 && s_dev.stream() == devices::gs::Stream::None) {
        unlock_engine_build();
    }
}

} // namespace machine::gs
