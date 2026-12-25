// SPDX-License-Identifier: MIT
// Beta Disk платы. Поток и обработчики шины выполняются из банков ОЗУ
// DivMMC 8-15 (SOUNDSINTH_BDI_CODE), как ВГ93, дисковод и диск (библиотека
// soundsinth_bdi): на пути шины флеша быть не должно. Остальное - во флеше:
// сюда приходят и до заполнения банков, и без поднятого Beta Disk.
//
// Образы - на Core1 в основном витке (bdi_poll, вызовы навигатора) и при
// загрузке на Core0 (bdi_reserve); носитель отсюда читается без рекурсии в
// его драйвер. Тома FatFs подключает навигатор.
#include "devices/bdi/bdi.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "util/align.h"
#include "util/fnv1a.h"

#include "devices/hal/bus_worker.h"
#include "devices/hal/media.h"
#include "devices/hal/z80_dos.h"
#include "devices/storage/storage.h"
#include "devices/storage/volumes.h"

namespace devices::bdi {

// --- Поток ---

namespace {

// Ядро поднятого Beta Disk, иначе nullptr. Живёт в банках BDI.
BdiHost* s_host = nullptr;

// Дисковод: блок PSRAM (образ, сторож, буферы образа) берётся при загрузке
// и переиспользуется при каждой вставке; образ лежит в начале блока.
struct DriveSlot {
    uint8_t* block;
    bool loaded;
    char name[16];
    MediaDisk* image() const { return loaded ? std::launder(reinterpret_cast<MediaDisk*>(block)) : nullptr; }
};
DriveSlot s_drive[kDrives] = {};

// DRQ снят: разряд в #FF и в статусе (разряд 1) - у команд II/III DRQ и
// есть этот разряд.
inline void drop_drq(uint8_t* cells) {
    cells[kRegSys]    &= static_cast<uint8_t>(~kSysDrqBit);
    cells[kRegStatus] &= static_cast<uint8_t>(~kStDrqBit);
}

} // namespace

SOUNDSINTH_BDI_CODE("bdi_init") void BdiHost::init(uint64_t now, hal::ClockFn clock) {
    clock_ = clock;
    off_   = now;
    last_  = 0;
    head_.store(0, std::memory_order_relaxed);
    tail_ = 0;
    for (Ev& e : ring_) {
        e.ready = 0;
    }
    st_      = {};
    trace_n_ = 0;
    frozen_  = false;
    vg93_    = Vg93{};
    vg93_.reset(0);
    publish(0);
}

// Чтения (только снявшие INTRQ или DRQ) не получают последние kReserve мест:
// поток, занятый разбором, иначе терял бы запись команды. Принятое событие
// будит поток.
SOUNDSINTH_BDI_CODE("bdi_push") void BdiHost::push(uint8_t port, uint8_t v, uint32_t stamp, bool write) {
    const uint32_t room = write ? kRing : kRing - kReserve;
    uint32_t h          = head_.load(std::memory_order_relaxed);
    do {
        if (h - tail_ >= room) {
            st_.lost++;
            return;
        }
    } while (!head_.compare_exchange_weak(h, h + 1, std::memory_order_relaxed));
    Ev& e   = ring_[h % kRing];
    e.stamp = stamp;
    e.port  = port;
    e.v     = v;
    std::atomic_signal_fence(std::memory_order_release);
    e.ready = 1;
    hal::bus_worker_kick();
}

SOUNDSINTH_BDI_CODE("bdi_bus_write") void BdiHost::bus_write(uint8_t port, uint8_t v, uint32_t stamp) {
    if (port == kPortCmd) cells_[kRegSys] &= static_cast<uint8_t>(~kSysIntrqBit);
    if (port == kPortData && (cells_[kRegSys] & kSysDrqBit) != 0) drop_drq(cells_);
    push(port, v, stamp);
}

SOUNDSINTH_BDI_CODE("bdi_bus_read_done") void BdiHost::bus_read_done(uint8_t port, uint32_t stamp) {
    rd_.port[slot(port)]++;
    if (port == kPortCmd) {
        rd_.polls++;
        if ((cells_[kRegStatus] & kStIndexBit) != 0) rd_.index++;
        if ((cells_[kRegStatus] & kStNotReadyBit) != 0) rd_.not_ready++;
    }
    if (port == kPortCmd && (cells_[kRegSys] & kSysIntrqBit) != 0) {
        cells_[kRegSys] &= static_cast<uint8_t>(~kSysIntrqBit);
        push(kReadStatus, 0, stamp, false);
    } else if (port == kPortData && (cells_[kRegSys] & kSysDrqBit) != 0) {
        drop_drq(cells_);
        push(kReadData, 0, stamp, false);
    }
}

SOUNDSINTH_BDI_CODE("bdi_publish") void BdiHost::publish(uint64_t t) {
    cells_[kRegStatus] = vg93_.status(t);
    cells_[kRegTrack]  = vg93_.reg(kRegTrack);
    cells_[kRegSector] = vg93_.reg(kRegSector);
    cells_[kRegData]   = vg93_.reg(kRegData);
    cells_[kRegSys]    = vg93_.sys();
}

// Обращение - в момент диска по метке, но не раньше прошлого и не позже
// неопубликованной смены автомата.
SOUNDSINTH_BDI_CODE("bdi_apply") void BdiHost::apply(const Ev& e, uint64_t now) {
    const uint64_t at = now - static_cast<uint32_t>(static_cast<uint32_t>(now) - e.stamp);
    uint64_t t        = at - off_;
    const uint64_t d  = vg93_.due();
    if (t >= d) t = d - 1;
    if (t < last_) t = last_;
    last_ = t;
    st_.events++;
    switch (e.port) {
        case kReset:
            vg93_.reset(t);
            break;
        case kReady:
            vg93_.source_ready(e.v, t);
            break;
        case kSwap:
            vg93_.swap(t);
            break;
        case kInsert:
            vg93_.insert(e.v, pending_[e.v], t);
            inserted_.fetch_add(1, std::memory_order_release);
            break;
        case kReadStatus:
            vg93_.read(kRegStatus, t);
            break;
        case kReadData:
            vg93_.read(kRegData, t);
            reads_++;
            break;
        default:
            if (e.port == kPortCmd) {
                reads_  = 0;
                rd_cmd_ = rd_;
            }
            if (e.port == kPortSystem) sys_w_ = e.v;
            vg93_.write(slot(e.port), e.v, t);
    }
}

SOUNDSINTH_BDI_CODE("bdi_end_trace") void BdiHost::end_trace() {
    const bool busy = (vg93_.status(last_) & kStBusyBit) != 0;
    if (busy_ && !busy && !is_force(vg93_.command())) {
        trace_[trace_n_++ % kTrace] = Trace{vg93_.command(), vg93_.status(last_), vg93_.reg(kRegTrack), vg93_.reg(kRegSector), reads_, sys_w_};
    }
    busy_ = busy;
}

SOUNDSINTH_BDI_CODE("bdi_service") uint64_t BdiHost::service() {
    st_.runs++;
    for (;;) {
        const uint64_t now = clock_();
        // Обращения до публикации - раньше смены.
        for (Ev* e; (e = &ring_[tail_ % kRing])->ready != 0;) {
            std::atomic_signal_fence(std::memory_order_acquire);
            if (static_cast<int32_t>(static_cast<uint32_t>(now) - e->stamp) < 0) break; // положено после взятия now
            apply(*e, now);
            e->ready = 0;
            tail_    = tail_ + 1;
        }
        // Под секцией - не пришло ли обращение за время разбора. Публикация
        // поверх него вернула бы DRQ, который обработчик чтения уже снял, и
        // Z80 прочитал бы байт дважды: разбор - раньше, с новым now.
        const uint32_t lock = hal::bus_worker_lock();
        if (ring_[tail_ % kRing].ready != 0) {
            hal::bus_worker_unlock(lock);
            continue;
        }
        const uint64_t d = vg93_.due();
        if (d == kNever || d + off_ > now) {
            publish(now - off_);
            hal::bus_worker_unlock(lock);
            end_trace();
            return d == kNever ? kNever : d + off_;
        }
        // Навигатор: смена ждёт выхода. Вышли - она через байт: Z80 успеет
        // дочитать байт, на котором его остановил NMI.
        if (paused_ != nullptr && paused_()) {
            if (!frozen_) st_.pauses++;
            frozen_ = true;
            hal::bus_worker_unlock(lock);
            return now + kPausePoll;
        }
        if (frozen_) {
            frozen_            = false;
            const uint64_t to  = now + kByte - d;
            st_.paused        += to - off_;
            off_               = to;
            hal::bus_worker_unlock(lock);
            continue;
        }
        const uint64_t late = now - (d + off_);
        if (late > st_.late_max) st_.late_max = static_cast<uint32_t>(late);
        if (late > 16 * kHalfPerUs) st_.late16++;
        if (late > kLateSlack) {
            off_        += late;
            st_.stretch += late;
        }
        vg93_.step();
        last_ = d;
        publish(d);
        hal::bus_worker_unlock(lock);
        end_trace();
    }
}

// --- Обработчики шины и подъём ---

namespace {

// Эмулятор включается целиком: ВГ93 машины получает и команды для дисковода
// платы и без индекса виснет до D0 или /MR.
bool s_ext             = false;
bool s_on              = true; // эмулятор включён
volatile int8_t s_want = -1;   // заказ на сброс: 1 - включить, 0 - выключить, -1 - нет
volatile uint8_t s_sel = 0;    // дисковод последней записи в #FF, для журнала
bool s_answers         = true; // ячейки стоят на портах

SOUNDSINTH_BDI_CODE("bdi_route") void route() {
    const bool on = s_on;
    if (on == s_answers) return;
    s_answers = on;
    // Номера портов счётом: таблица kBdiPorts во флеше.
    for (unsigned i = 0; i < 4u; i++) {
        const auto p = static_cast<uint8_t>(kPortCmd + (i << 5));
        hal::z80_port_dos_route(p, on ? s_host->cell(p) : nullptr);
    }
    hal::z80_port_dos_route(kPortSystem, on ? s_host->cell(kPortSystem) : nullptr);
}

SOUNDSINTH_BDI_CODE("bdi_on_write") void on_write(uint8_t port, uint8_t v) {
    if (!s_on) return;
    if (!hal::z80_dos_active()) {
        s_host->note_outside();
        return;
    }
    if (port == kPortSystem) s_sel = static_cast<uint8_t>(v & kSysDriveMask);
    s_host->bus_write(port, v, hal::bus_clock_stamp());
}

SOUNDSINTH_BDI_CODE("bdi_on_read_done") void on_read_done(uint8_t port) {
    s_host->bus_read_done(port, hal::bus_clock_stamp());
}

SOUNDSINTH_BDI_CODE("bdi_worker") void worker() {
    const uint64_t now  = hal::bus_clock_now();
    const uint64_t next = s_host->service();
    s_host->note_busy(hal::bus_clock_now() - now);
    hal::bus_worker_alarm(next);
}

} // namespace

bool bdi_up() {
    return s_host != nullptr;
}

void bdi_set_ext(bool on) {
    s_ext = on;
    s_on  = !on;
}

bool bdi_ext() {
    return s_ext;
}

bool bdi_emulator_on() {
    return s_on;
}

bool bdi_emulator_waiting() {
    return s_want >= 0;
}

// Включение - сразу: машина стоит в навигаторе, ВГ93 платы - в исходное.
// Выключение - на сбросе машины: её ВГ93 мог зависнуть на командах для
// дисководов платы.
void bdi_emulator_request(bool on) {
    if (!s_ext) return;
    if (!on) {
        s_want = 0;
        platform::debug_logf("bdi: the emulator turns off on the next machine reset\n");
        return;
    }
    s_want = -1;
    if (s_host == nullptr || s_on) return;
    s_host->machine_reset(hal::bus_clock_stamp());
    s_on                = true;
    const uint32_t lock = hal::bus_worker_lock();
    route();
    hal::bus_worker_unlock(lock);
    platform::debug_logf("bdi: the emulator is on\n");
}

SOUNDSINTH_INIT_CODE bool bdi_start(uint8_t* mem, size_t bytes) {
    if (bytes < sizeof(BdiHost)) {
        platform::debug_logf("bdi: banks %u B, need %u\n", static_cast<unsigned>(bytes), static_cast<unsigned>(sizeof(BdiHost)));
        return false;
    }
    s_host = new (mem) BdiHost;
    s_host->init(hal::bus_clock_now(), hal::bus_clock_now);
    s_host->use_pause(hal::z80_nav_open);
    // Всё или ничего: без ячейки хоть на одном порту ядра нет, поставленные
    // снимаются - иначе при DOS отвечала бы мёртвая ячейка.
    for (uint32_t i = 0; i < std::size(kBdiPorts); i++) {
        const uint8_t p = kBdiPorts[i];
        if (!hal::z80_port_dos_cell(p, s_host->cell(p))) {
            for (uint32_t k = 0; k < i; k++) {
                hal::z80_port_dos_cell(kBdiPorts[k], nullptr);
            }
            s_host = nullptr;
            platform::debug_logf("bdi: port 0x%02X has no cell, Beta Disk off\n", p);
            return false;
        }
    }
    // Событие кольца будит поток: поток - раньше первого события, образы -
    // раньше обращений Z80.
    hal::bus_worker_init(worker);
    for (int d = 0; d < kDrives; d++) {
        const DriveSlot& f = s_drive[d];
        if (!f.loaded) continue;
        s_host->insert(d, f.image(), hal::bus_clock_stamp());
        platform::debug_logf("bdi: %c: %s\n", 'A' + d, f.name);
    }
    s_answers = true;
    route();
    if (s_ext) platform::debug_log("bdi: TRDOS EXT BDI, the board Beta Disk is off until switched on in the navigator\n");
    for (const uint8_t p : kBdiPorts) {
        hal::z80_port_on_write(p, on_write);
    }
    hal::z80_port_dos_on_read_done(on_read_done);
    hal::bus_worker_kick();
    return true;
}

// --- Образы в дисководах ---

namespace {

// Буферы образа на носителе (цилиндр и его дорожки, очередь записи, сектора
// и дорожки без места в файле).
constexpr uint32_t kImageArena = MediaDisk::kArenaBytes;
constexpr uint32_t kImageBytes = util::align_up(sizeof(MediaDisk), 8u);

// Сторож образа: где файл лежал при вставке. Машина или утилита писали на
// носитель - участки сверяются заново по тому же пути; совпали - запись
// идёт дальше, иначе образ только для чтения до новой вставки: писать по
// старым участкам значит портить чужие файлы. Живёт в блоке дисковода
// после образа и меняется вместе с ним при обмене A и B.
struct Guard {
    hal::Medium medium;
    uint8_t vol;
    bool set;                 // диск из файлов: путей нет, сверять нечем
    bool refused;             // сверка не сошлась: запись закрыта
    uint32_t since;           // storage_changes на последней сверке
    uint32_t serial, sectors; // носитель при вставке
    uint32_t sum;             // свёртка участков и длины файла
    char path[260];
};
constexpr uint32_t kGuardBytes = util::align_up(sizeof(Guard), 8u);
// Блок дисковода: образ, сторож, буферы образа.
constexpr uint32_t kGuardAt    = kImageBytes;
constexpr uint32_t kArenaAt    = kGuardAt + kGuardBytes;
constexpr uint32_t kBlockBytes = kArenaAt + kImageArena;

// Карта кластеров и участки файла - в PSRAM, не на стеке.
struct Work {
    storage::FileMapWord map[storage::file_map_words(MediaDisk::kMaxExtents)];
    hal::MediaExtent ext[MediaDisk::kMaxExtents];
};

Work* s_work = nullptr;

// Диск из файлов в сборке (bdi_set_*).
struct SetBuild {
    MediaDisk* img;
    int drive;
    uint8_t vol;
    unsigned files;
};
SetBuild s_set = {};

ImageFormat format_of(const char* name) {
    const char* const dot = std::strrchr(name, '.');
    if (dot == nullptr) return ImageFormat::Unknown;
    const char e0 = static_cast<char>(dot[1] | 0x20), e1 = static_cast<char>(dot[2] | 0x20);
    return e0 == 't' && e1 == 'r' ? ImageFormat::Trd : e0 == 's' && e1 == 'c' ? ImageFormat::Scl : ImageFormat::Unknown;
}

// Последний элемент пути: "SD:/A/B.TRD" -> "B.TRD".
const char* base_name(const char* path) {
    const char* const s = std::strrchr(path, '/');
    return s != nullptr ? s + 1 : path;
}

// Чистый образ в блоке дисковода drive. Новый образ ложится на место
// прежнего без деструктора.
static_assert(std::is_trivially_destructible_v<MediaDisk>, "the drive block is reused without destroying the old image");
MediaDisk* fresh(int drive) {
    return new (s_drive[drive].block) MediaDisk;
}

// Буферы образа в блоке дисковода drive.
uint8_t* image_bufs(int drive) {
    return s_drive[drive].block + kArenaAt;
}

// Образ img (nullptr - пусто) - ядру ВГ93 в дисковод drive; ставит его
// поток, inserted() растёт.
void plug(int drive, MediaDisk* img) {
    if (s_host == nullptr) return;
    s_host->insert(drive, img, hal::bus_clock_stamp());
}

// Образ из блока дисковода (после fresh) - вставлен, ядру ВГ93.
void put(int drive, const char* name) {
    DriveSlot& f = s_drive[drive];
    f.loaded     = true;
    std::snprintf(f.name, sizeof(f.name), "%s", name);
    plug(drive, f.image());
}

// Участки файла full тома vol в s_work->ext.
int file_extents(uint8_t vol, const char* full, uint32_t* size_out, uint8_t* head) {
    return storage::file_extents(vol, full, s_work->ext, MediaDisk::kMaxExtents, s_work->map, size_out, head, kHobetaHead);
}

uint32_t extents_sum(int n, uint32_t size) {
    using util::fnv1a;
    const uint32_t h = fnv1a(util::kFnvSeed, reinterpret_cast<const uint8_t*>(s_work->ext), sizeof(hal::MediaExtent) * static_cast<size_t>(n));
    return fnv1a(h, reinterpret_cast<const uint8_t*>(&size), sizeof(size));
}

Guard& guard_of(int drive) {
    return *reinterpret_cast<Guard*>(s_drive[drive].block + kGuardAt);
}

// Образ на прежнем месте: носитель тот же, и файлы на нём не двигали либо
// участки файла по тому же пути совпали со вставкой.
bool recheck_image_place(Guard& g) {
    if (g.refused) return false;
    const hal::MediaState& st = hal::media_state(g.medium);
    const uint32_t now        = storage::storage_changes(g.medium);
    const bool same_medium    = st.serial == g.serial && st.sectors == g.sectors;
    if (same_medium && now == g.since) return true;
    if (same_medium && !g.set && storage::volume_refresh(g.vol)) {
        uint32_t size = 0;
        const int n   = file_extents(g.vol, g.path, &size, nullptr);
        if (n > 0 && extents_sum(n, size) == g.sum) {
            g.since = now;
            return true;
        }
    }
    g.refused = true;
    platform::debug_logf("bdi: %s - the medium changed since the image was inserted, writes refused; insert it again\n", g.set ? "file set" : g.path);
    return false;
}

bool image_rd(void* user, uint32_t lba, uint8_t* dst) {
    return storage::storage_tool_read(static_cast<Guard*>(user)->medium, lba, dst);
}

bool image_wr(void* user, uint32_t lba, const uint8_t* src) {
    Guard& g = *static_cast<Guard*>(user);
    return recheck_image_place(g) && storage::storage_image_write(g.medium, lba, src);
}

// Сторож дисковода drive для образа тома vol. path nullptr или длиннее
// буфера - сверять нечем: после записи машины на носитель образ только
// для чтения.
hal::SectorIo guard_open(int drive, uint8_t vol, const char* path) {
    Guard& g                  = guard_of(drive);
    g                         = Guard{};
    g.medium                  = storage::volume_medium(vol);
    g.vol                     = vol;
    const hal::MediaState& st = hal::media_state(g.medium);
    g.serial                  = st.serial;
    g.sectors                 = st.sectors;
    g.since                   = storage::storage_changes(g.medium);
    g.set                     = path == nullptr || std::strlen(path) >= sizeof(g.path);
    if (!g.set) std::memcpy(g.path, path, std::strlen(path) + 1u);
    return hal::SectorIo{&image_rd, &image_wr, &g};
}

} // namespace

bool bdi_image_name(const char* name) {
    return format_of(name) != ImageFormat::Unknown;
}

// Сколько ждать, пока ядро возьмёт извлечение диска.
constexpr uint32_t kEjectWaitUs = 50000;

// Дисковод пуст: поток снимает источник, очередь записи дописывается в файл.
// Поток не снял источник за kEjectWaitUs (событие потеряно на полном кольце) -
// образ остаётся вставленным: поток держит указатель на блок, и новый образ
// поверх него переписал бы объект под работающим ядром ВГ93.
bool bdi_eject(int drive) {
    MediaDisk* const old = s_drive[drive].image();
    if (old == nullptr) return true;
    bool taken = true;
    if (s_host != nullptr) {
        const uint32_t was = s_host->inserted();
        plug(drive, nullptr);
        const uint32_t t0 = platform::mono_us();
        while (s_host->inserted() == was && platform::mono_us() - t0 < kEjectWaitUs) {
        }
        taken = s_host->inserted() != was;
    }
    while (!old->idle()) {
        old->service();
    }
    if (!taken) {
        platform::debug_logf("bdi: %c: eject not taken in %" PRIu32 " ms, events lost %" PRIu32 ", the image stays\n", 'A' + drive, kEjectWaitUs / 1000u,
                             s_host->stats().lost);
        return false;
    }
    s_drive[drive].loaded  = false;
    s_drive[drive].name[0] = 0;
    return true;
}

bool bdi_mount(int drive, uint8_t vol, const char* full, bool read_only) {
    if (!bdi_eject(drive)) return false;
    const ImageFormat fmt  = format_of(full);
    const hal::SectorIo io = guard_open(drive, vol, full);
    uint32_t size          = 0;
    const int n            = fmt != ImageFormat::Unknown ? file_extents(vol, full, &size, nullptr) : storage::kExtentsNoFile;
    if (n <= 0) {
        platform::debug_logf("bdi: %s - not a TRD/SCL, not opened or more than %d fragments\n", full, MediaDisk::kMaxExtents);
        return false;
    }
    guard_of(drive).sum  = extents_sum(n, size);
    MediaDisk* const img = fresh(drive);
    if (!img->open(fmt, io, s_work->ext, n, size, read_only, image_bufs(drive))) {
        platform::debug_logf("bdi: %s - not an image\n", full);
        return false;
    }
    put(drive, base_name(full));
    platform::debug_logf("bdi: %c: %s%s\n", 'A' + drive, full, read_only ? " (read only)" : "");
    return true;
}

const char* bdi_drive_name(int drive) {
    return s_drive[drive].name;
}

bool bdi_drive_writable(int drive) {
    const MediaDisk* const img = s_drive[drive].image();
    return img != nullptr && !img->write_protect();
}

bool bdi_set_begin(int drive, uint8_t vol) {
    s_set = {};
    if (!bdi_eject(drive)) return false;
    MediaDisk* const img = fresh(drive);
    if (!img->open_set(guard_open(drive, vol, nullptr), image_bufs(drive))) return false;
    s_set = SetBuild{img, drive, vol, 0};
    return true;
}

// NoFile - файл не открылся; Fragments - кусков больше, чем держит карта
// файла или пул набора (пределы диска проверены при отметке).
SetAdd bdi_set_add(const char* full, const char* name, uint32_t size) {
    uint8_t head[kHobetaHead];
    const bool hob = hobeta(name, size);
    const int n    = file_extents(s_set.vol, full, &size, hob ? head : nullptr);
    if (n <= 0 || !s_set.img->add(name, size, hob ? head : nullptr, s_work->ext, n)) {
        const bool no_file = n == storage::kExtentsNoFile;
        platform::debug_logf("bdi: set: %s - %s\n", name, no_file ? "not opened" : "too fragmented");
        return no_file ? SetAdd::NoFile : SetAdd::Fragments;
    }
    s_set.files++;
    return SetAdd::Ok;
}

void bdi_set_end(const char* where) {
    s_set.img->seal();
    char name[sizeof(DriveSlot::name)];
    std::snprintf(name, sizeof(name), "FILES: %u", s_set.files);
    put(s_set.drive, name);
    platform::debug_logf("bdi: %c: %u files of %s as a TR-DOS disk, %d cylinders\n", 'A' + s_set.drive, s_set.files, where, s_set.img->cylinders());
}

// Блоки PSRAM дисководов - навсегда, при загрузке, одним блоком: отметок
// постоянных блоков в PSRAM мало, одна на BDI вместо пяти. Образы вставляет
// навигатор.
static_assert(kBlockBytes % 8u == 0, "drive blocks are 8-byte aligned slices");
bool bdi_reserve(PsramTakeFn take) {
    uint8_t* const m = take(kDrives * kBlockBytes + util::align_up(sizeof(Work), 8u));
    if (m == nullptr) return false;
    for (int d = 0; d < kDrives; d++) {
        s_drive[d].block = m + d * kBlockBytes;
    }
    s_work = reinterpret_cast<Work*>(m + kDrives * kBlockBytes);
    return true;
}

void bdi_poll() {
    if (s_host == nullptr) return;
    for (int d = 0; d < kDrives; d++) {
        MediaDisk* const img = s_drive[d].image();
        if (img != nullptr && img->service()) {
            s_host->source_ready(d, hal::bus_clock_stamp());
        }
    }
}

void bdi_swap_ab() {
    if (s_host == nullptr || !s_drive[0].loaded || !s_drive[1].loaded) return;
    // Образ живёт в блоке своего дисковода: запись меняется целиком, с блоком.
    std::swap(s_drive[0], s_drive[1]);
    s_host->swap_ab(hal::bus_clock_stamp());
    platform::debug_logf("bdi: A <-> B: A %s, B %s\n", s_drive[0].name, s_drive[1].name);
}

void bdi_machine_reset() {
    if (s_host == nullptr) return;
    if (const int8_t want = s_want; want >= 0) {
        s_want              = -1;
        s_on                = want != 0;
        const uint32_t lock = hal::bus_worker_lock();
        route();
        hal::bus_worker_unlock(lock);
        platform::debug_logf("bdi: the emulator is %s\n", s_on ? "on" : "off");
    }
    s_host->machine_reset(hal::bus_clock_stamp());
}

namespace {

// Строки журнала bdi_log_line.
void log_events(const BdiHost& h, char* out, size_t cap) {
    const BdiHost::Stats& s = h.stats();
    std::snprintf(out, cap,
                  "bdi: events %" PRIu32 " runs %" PRIu32 " lost %" PRIu32 " outside %" PRIu32 " | late max %" PRIu32 " us, over 16 us %" PRIu32
                  ", disk stopped %" PRIu32 " ms | busy max %" PRIu32 " us\n",
                  s.events, s.runs, s.lost, s.outside, s.late_max / kHalfPerUs, s.late16, static_cast<uint32_t>(s.stretch / (1000u * kHalfPerUs)),
                  s.busy_max / kHalfPerUs);
}

void log_ends(const BdiHost& h, char* out, size_t cap) {
    const BdiHost::Stats& s = h.stats();
    const Vg93::Stats& f    = h.vg93().stats();
    std::snprintf(out, cap,
                  "bdi: ends %" PRIu32 " lost %" PRIu32 " crc %" PRIu32 " rnf %" PRIu32 " | source waits %" PRIu32 " max %" PRIu32
                  " ms | cmd %02X cyl %d head %d | nav pauses %" PRIu32 ", %" PRIu32 " ms\n",
                  f.ends, f.lost, f.crc, f.rnf, f.waits, f.wait_max / (1000u * kHalfPerUs), h.vg93().command(), h.vg93().cylinder(),
                  static_cast<int>(h.vg93().hld()), s.pauses, static_cast<uint32_t>(s.paused / (1000u * kHalfPerUs)));
}

void log_media(char* out, size_t cap) {
    // Сбои носителя: непрочитанный сектор машина получает с ошибкой CRC;
    // незаписанный теряется.
    uint32_t rd[kDrives] = {}, wr[kDrives] = {};
    for (int d = 0; d < kDrives; d++) {
        if (const MediaDisk* const m = s_drive[d].image()) {
            rd[d] = m->read_errors();
            wr[d] = m->write_errors();
        }
    }
    std::snprintf(out, cap, "bdi: media A read errors %" PRIu32 " write errors %" PRIu32 " | B read errors %" PRIu32 " write errors %" PRIu32 "\n", rd[0],
                  wr[0], rd[1], wr[1]);
}

void log_reads(const BdiHost& h, char* out, size_t cap) {
    // Чтения, на которые ответила плата, и опросы статуса после последней
    // команды: "нет диска" у TR-DOS - по ним.
    const BdiHost::Reads& r = h.reads();
    const BdiHost::Reads c  = h.reads_since_command();
    std::snprintf(out, cap,
                  "bdi: sys %02X sel %u answers %u | reads cmd %" PRIu32 " trk %" PRIu32 " sec %" PRIu32 " data %" PRIu32 " sys %" PRIu32
                  " | since cmd: polls %" PRIu32 " index %" PRIu32 " not ready %" PRIu32 ", status %02X\n",
                  h.sys_written(), static_cast<unsigned>(s_sel), s_answers ? 1u : 0u, r.port[0], r.port[1], r.port[2], r.port[3], r.port[4], c.polls, c.index,
                  c.not_ready, h.cell(kPortCmd)[0]);
}

// След концов команд: сколько уже выведено, по kTracePerLine на строку.
constexpr uint32_t kTracePerLine = 7;
uint32_t s_trace_logged          = 0;

// cmd trk:sec st reads /sys. false - нового следа нет.
bool log_trace(const BdiHost& h, char* out, size_t cap) {
    const uint32_t m = h.trace_count();
    if (m - s_trace_logged > BdiHost::kTrace) s_trace_logged = m - BdiHost::kTrace;
    if (s_trace_logged == m) return false;
    int k = std::snprintf(out, cap, "bdi: trace %" PRIu32 ":", s_trace_logged);
    for (uint32_t i = 0; i < kTracePerLine && s_trace_logged != m && k >= 0 && static_cast<size_t>(k) < cap; i++) {
        const BdiHost::Trace& t  = h.trace(s_trace_logged++);
        k                       += std::snprintf(out + k, cap - static_cast<size_t>(k), " %02X %u:%u %02X %u/%02X", t.cmd, t.trk, t.sec, t.st, t.reads, t.sys);
    }
    if (k >= 0 && static_cast<size_t>(k) + 1u < cap) std::snprintf(out + k, cap - static_cast<size_t>(k), "\n");
    return true;
}

} // namespace

// Обращения, опоздания потока, концы команд с ошибками, ожидания цилиндра,
// дальше след концов команд с прошлого вывода. Без них "TR-DOS не видит
// диск" не отличить от "к портам не обращались".
bool bdi_log_line(int line, char* out, size_t cap) {
    if (s_host == nullptr) return false;
    const BdiHost& h = *s_host;
    switch (line) {
        case 0:
            log_events(h, out, cap);
            return true;
        case 1:
            log_ends(h, out, cap);
            return true;
        case 2:
            log_media(out, cap);
            return true;
        case 3:
            log_reads(h, out, cap);
            return true;
        default:
            return log_trace(h, out, cap);
    }
}

} // namespace devices::bdi
