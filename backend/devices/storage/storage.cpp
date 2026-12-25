// SPDX-License-Identifier: MIT
// Арбитр носителя. Сам носитель - за контрактом порта.

#include "devices/storage/storage.h"

#include <atomic>
#include <cinttypes>
#include <cstring>
#include <new>

#include "platform/hot_path.h"
#include "platform/log.h"

#include "util/le_bytes.h"

#include "devices/hal/media.h"
#include "devices/storage/fat_layout.h"
#include "devices/storage/partition.h"
#include "devices/storage/storage_host.h"

namespace devices::storage {
namespace {

// --- Кэш чтения ---
//
// Прямого отображения: номер сектора по модулю числа строк. Не LRU и не
// ассоциативный: при одном писателе и быстром носителе выигрыш меньше
// цены лишнего состояния, промах стоит чтения сектора с носителя.
//
// Кэш общий для всех клиентов, поэтому он здесь, а не в эмуляторе. Но
// носитель у строки свой: когда хосту досталась флешка, а плате карта,
// один и тот же номер сектора значит на них разное.

constexpr uint32_t kLines = kCacheSectors;

struct CacheLine {
    uint32_t lba                    = 0;
    hal::Medium medium              = hal::Medium::Card;
    bool valid                      = false;
    uint8_t data[hal::kSectorBytes] = {};
};

static_assert(sizeof(CacheLine) * kLines == kLineCacheBytes);

CacheLine* s_lines = nullptr; // nullptr - построчного кэша нет

CacheLine& line_for(uint32_t lba) {
    return s_lines[lba % kLines];
}

// Попадания и промахи по сторонам: нулевая - плата, дальше хозяева
// эмуляторов.
constexpr uint8_t kStatBoard = 0;
constexpr uint8_t kStatSides = kSdOwnerCount + 1u;

uint8_t stat_side_of(SdOwner owner) {
    return static_cast<uint8_t>(static_cast<uint8_t>(owner) + 1u);
}
uint32_t s_hits[kStatSides]   = {};
uint32_t s_misses[kStatSides] = {};

void count(bool hit, uint8_t side) {
    ++(hit ? s_hits : s_misses)[side < kStatSides ? side : 0u];
}

// Носитель каждого эмулятора. Умолчание - карта: до разбора настроек
// флешки всё равно нет.
hal::Medium s_emulator_medium[kSdOwnerCount] = {hal::Medium::Card, hal::Medium::Card, hal::Medium::Card};

std::atomic<uint8_t> s_writer[hal::kMediumCount] = {{static_cast<uint8_t>(SdOwner::None)}, {static_cast<uint8_t>(SdOwner::None)}};
std::atomic<uint32_t> s_writes_denied{0};
// Записи, которые могли переложить файлы. Пишет только цикл Core1.
uint32_t s_changes[hal::kMediumCount] = {};

// Чужой номер (None) - носитель DivMMC, а не отказ: номер приходит от
// автомата эмулятора, не с шины, и отдаётся только носитель.
hal::Medium medium_of(SdOwner owner) {
    const uint8_t i = static_cast<uint8_t>(owner);
    return s_emulator_medium[i < kSdOwnerCount ? i : 0u];
}

// Носитель платы - всегда карта. Эмуляторы карты берут носитель по номеру
// хозяина.
constexpr hal::Medium kBoardMedium = hal::Medium::Card;

SectorWrittenFn s_sector_written = nullptr;
// Пропуск хоста вперёд. s_yielding - не входить повторно: обслуживание
// шины из пропуска могло бы позвать фоновое чтение.
util::ServiceFn s_host_yield = nullptr;
void* s_host_yield_user      = nullptr;
bool s_yielding              = false;

// Единица арбитража - сектор: перед каждым обращением фонового клиента к
// носителю. Раза на страницу распаковщика мало: между ними f_lseek читает
// FAT по цепочке кластеров, и заказ esxDOS ждёт до 40 мс. Только перед
// обращением: попадание в кэш носитель не трогает, и пропускать некого.
void yield_to_host() {
    if (s_host_yield == nullptr || s_yielding) return;
    s_yielding = true;
    s_host_yield(s_host_yield_user);
    s_yielding = false;
}

void cache_drop_all() {
    if (s_lines == nullptr) return;
    for (uint32_t i = 0; i < kLines; ++i) {
        s_lines[i].valid = false;
    }
}

// Положить сектор в кэш. Строка одна на класс номеров, чужой сектор
// вытесняется.
void SOUNDSINTH_HOT_PATH(cache_put)(uint32_t lba, hal::Medium m, const uint8_t* data) {
    if (s_lines == nullptr) return;
    CacheLine& ln = line_for(lba);
    std::memcpy(ln.data, data, hal::kSectorBytes);
    ln.lba    = lba;
    ln.medium = m;
    ln.valid  = true;
}

// Выбросить строку, если она держит этот сектор этого носителя.
void cache_drop_line(uint32_t lba, hal::Medium m) {
    if (s_lines == nullptr) return;
    CacheLine& ln = line_for(lba);
    if (ln.lba == lba && ln.medium == m) ln.valid = false;
}

// --- Блочное упреждение ---
//
// Носитель, у которого пачка секторов дешевле одиночных, читается
// блоками: промах тянет весь блок одной командой, дальше остальные
// секторы достаются без обращения к носителю. Замер флешки: восемь
// секторов одной командой стоят 3877 мкс против 7160 у восьми одиночных.
//
// Вытеснение по давности, а не отображением по номеру: блоков мало и они
// большие, и при чтении подряд отображение выбрасывало бы тот, который
// вот-вот понадобится.
//
// Построчного кэша это не отменяет: тот ловит повторы (таблица FAT,
// каталог), а этот - чтение подряд. Носитель, у которого пачка не
// дешевле, сюда не заходит.
struct Block {
    uint32_t base = 0; // первый сектор блока, кратен своему размеру
    bool valid    = false;
    uint32_t used = 0; // отметка давности
};

// По носителю свой набор: стороны карты и флешка друг друга не вытесняют.
Block s_blocks[hal::kMediumCount][kBlocksPerMedium];
uint32_t s_block_clock = 0;

// Буфер снаружи; нет буфера - нет блочного кэша. Писать в него только
// через writable: у платы запись в PSRAM идёт мимо кэша XIP.
uint8_t* s_block_buf                       = nullptr;
platform::WriteAliasFn s_block_write_alias = nullptr;

// Заказ предвыборки по носителю: блок, который стоит подтянуть, пока хост
// забирает нынешний. kNoPrefetch - заказа нет: база блока кратна его
// размеру и такой не бывает.
constexpr uint32_t kNoPrefetch              = 0xffffffffu;
uint32_t s_prefetch_base[hal::kMediumCount] = {kNoPrefetch, kNoPrefetch};
// Заказ сделан фоновым клиентом: перед наполнением блока хост пропускается
// вперёд, как перед одиночным чтением.
bool s_prefetch_background[hal::kMediumCount] = {};

uint32_t s_block_hits     = 0;
uint32_t s_block_fills    = 0;
uint32_t s_prefetch_fills = 0;

uint32_t medium_index(hal::Medium m) {
    const uint32_t i = static_cast<uint32_t>(m);
    return i < hal::kMediumCount ? i : 0u;
}

uint8_t* block_data(uint32_t mi, uint32_t bi) {
    return s_block_buf + (mi * kBlocksPerMedium + bi) * kCacheBlockBytes;
}

// Адрес для записи bytes байт буфера с p: через алиас записи, если он есть.
uint8_t* writable(uint8_t* p, uint32_t bytes) {
    return s_block_write_alias != nullptr ? s_block_write_alias(p, bytes) : p;
}

// Секторов в блоке носителя m; ноль - носитель блоками не читается (нет
// буфера или пачка не дешевле одиночных). Ширина пачки у носителя
// постоянна, поэтому сектор лежит только в блоке с базой lba - lba % size.
uint32_t s_block_run[hal::kMediumCount] = {};

// Ширины снимаются при подключении буфера и смене носителя: в горячем пути
// без вызова драйвера во флеше.
void take_block_runs() {
    for (uint32_t mi = 0; mi < hal::kMediumCount; ++mi) {
        const uint32_t run = s_block_buf != nullptr ? hal::media_run_sectors(static_cast<hal::Medium>(mi)) : 0u;
        s_block_run[mi]    = run <= 1u ? 0u : (run < kBlockSectors ? run : kBlockSectors);
    }
}

uint32_t SOUNDSINTH_HOT_PATH(block_size)(hal::Medium m) {
    return s_block_run[medium_index(m)];
}

// Номер годного блока с базой base в наборе носителя mi;
// kBlocksPerMedium - такого нет.
uint32_t SOUNDSINTH_HOT_PATH(block_find)(uint32_t mi, uint32_t base) {
    for (uint32_t i = 0; i < kBlocksPerMedium; ++i) {
        if (s_blocks[mi][i].valid && s_blocks[mi][i].base == base) return i;
    }
    return kBlocksPerMedium;
}

// Жертва: свободный, иначе самый давний. Своя у каждого носителя.
uint32_t block_victim(uint32_t mi) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < kBlocksPerMedium; ++i) {
        if (!s_blocks[mi][i].valid) return i;
        if (s_blocks[mi][i].used < s_blocks[mi][v].used) v = i;
    }
    return v;
}

// Наполнить блок одной командой. Признак годности ставится после чтения:
// оборвалось - блок остаётся негодным, а не отдаёт полмусора.
bool block_fill(uint32_t base, hal::Medium m, uint32_t run) {
    const uint32_t mi = medium_index(m);
    const uint32_t bi = block_victim(mi);
    Block& b          = s_blocks[mi][bi];
    b.valid           = false;
    uint8_t* dst      = writable(block_data(mi, bi), run * hal::kSectorBytes);
    if (!hal::media_read_run(m, base, run, dst)) return false;
    b.base  = base;
    b.used  = ++s_block_clock;
    b.valid = true;
    ++s_block_fills;
    return true;
}

void blocks_drop_all() {
    for (auto& per_medium : s_blocks) {
        for (Block& b : per_medium) {
            b.valid = false;
        }
    }
    for (uint32_t& p : s_prefetch_base) {
        p = kNoPrefetch;
    }
}

// Смена носителя (флешку вынули и вставили другую, карта пропала и
// вернулась) двигает поколение снимка. Строки, блоки и заказ упреждения
// после неё относятся к прежнему носителю и сбрасываются целиком, у обоих
// носителей: событие редкое, разбираться, чей, дороже.
uint32_t s_media_gen_seen = 0;

SOUNDSINTH_NOINLINE void drop_for_media_change(uint32_t gen) {
    s_media_gen_seen = gen;
    cache_drop_all();
    blocks_drop_all();
    take_block_runs();
}

SOUNDSINTH_ALWAYS_INLINE void follow_media_generation() {
    const uint32_t gen = hal::media_state_generation();
    if (gen != s_media_gen_seen) drop_for_media_change(gen);
}

// Годный блок с сектором lba носителя m и адрес сектора в нём; nullptr -
// сектор не в блоке.
Block* block_with(uint32_t lba, hal::Medium m, uint8_t** sector) {
    const uint32_t size = block_size(m);
    if (size == 0) return nullptr;
    const uint32_t mi   = medium_index(m);
    const uint32_t base = lba - lba % size;
    const uint32_t bi   = block_find(mi, base);
    if (bi == kBlocksPerMedium) return nullptr;
    *sector = block_data(mi, bi) + (lba - base) * hal::kSectorBytes;
    return &s_blocks[mi][bi];
}

} // namespace

// --- Публичное ---

void storage_attach_line_cache(uint8_t* buf) {
    s_lines = buf != nullptr ? new (buf) CacheLine[kLines]{} : nullptr;
}

void storage_attach_block_cache(uint8_t* buf, uint32_t bytes, platform::WriteAliasFn to_write) {
    if (buf != nullptr && bytes < kBlockCacheBytes) return;
    blocks_drop_all();
    s_block_buf         = buf;
    s_block_write_alias = to_write;
    take_block_runs();
}

bool storage_init() {
    // Кэш сбрасывается до инициализации: при смене носителя старые
    // секторы относятся к другой карте.
    cache_drop_all();
    blocks_drop_all();
    // Замок писателя живёт до перезагрузки, а это и есть её начало.
    for (std::atomic<uint8_t>& w : s_writer) {
        w.store(static_cast<uint8_t>(SdOwner::None), std::memory_order_relaxed);
    }
    const bool ok    = hal::media_init();
    s_media_gen_seen = hal::media_state_generation();
    return ok;
}

bool storage_present() {
    return hal::media_state(kBoardMedium).present;
}

uint32_t storage_sector_count() {
    return hal::media_state(kBoardMedium).sectors;
}

namespace {
// Посекторное чтение без блочного кэша: конфигуратор, старт до его
// подключения, плата без PSRAM. Во флеше - рабочему режиму не нужно.
SOUNDSINTH_NOINLINE bool read_sector(hal::Medium m, uint32_t lba, uint8_t* dst, bool background, uint8_t side) {
    if (s_lines != nullptr) {
        const CacheLine& ln = line_for(lba);
        if (ln.valid && ln.lba == lba && ln.medium == m) {
            std::memcpy(dst, ln.data, hal::kSectorBytes);
            count(true, side);
            return true;
        }
    }
    count(false, side);

    if (background) yield_to_host();
    if (!hal::media_read(m, lba, dst)) return false;
    // Фоновое чтение в кэш не кладётся: банк читается подряд и вымывал бы
    // FAT и каталог. У самого фонового попаданий нет (замер платы: 5 на 880
    // промахов).
    if (!background) cache_put(lba, m, dst);
    return true;
}

// side - сторона счётчиков: kStatBoard или stat_side_of(хозяин). Не встраивается:
// одна копия в SRAM на всех вызывающих.
SOUNDSINTH_NOINLINE bool SOUNDSINTH_HOT_PATH(read_from)(hal::Medium m, uint32_t lba, uint8_t* dst, bool background, uint8_t side) {
    // Наличие носителя - из снимка в SRAM: проверка идёт до кэша, и запрос
    // к драйверу во флеше замедлял бы и попадание, а заказа хоста ждёт Z80.
    follow_media_generation();
    const hal::MediaState& st = hal::media_state(m);
    if (dst == nullptr || !st.present || lba >= st.sectors) return false;

    // Носитель, у которого пачка дешевле одиночных, читается блоками. Блок
    // заказывается, только если лежит на носителе целиком: пачка за концом -
    // отказ карты и её переинициализация. Хвост короче блока читается
    // посекторно.
    const uint32_t size = block_size(m);
    if (size != 0) {
        const uint32_t base = lba - (lba % size);
        const uint32_t mi   = medium_index(m);
        const uint32_t bi   = block_find(mi, base);
        if (bi == kBlocksPerMedium) {
            count(false, side);
            // Спрошенный сектор отдаётся сразу одиночным чтением, а блок
            // заказывается фоном. Блок целиком стоит много дороже сектора
            // (замер флешки: 895 мкс за сектор против 455 на сектор в
            // пачке), и ждать его хосту незачем - остаток приедет, пока он
            // забирает этот.
            if (background) yield_to_host();
            if (!hal::media_read(m, lba, dst)) return false;
            if (base + size <= st.sectors) {
                s_prefetch_base[mi]       = base;
                s_prefetch_background[mi] = background;
            }
            return true;
        }
        count(true, side);
        ++s_block_hits;
        s_blocks[mi][bi].used = ++s_block_clock;
        std::memcpy(dst, block_data(mi, bi) + (lba - base) * hal::kSectorBytes, hal::kSectorBytes);
        // Дошли до второй половины блока - заказать следующий. Читают
        // подряд, и пока машина забирает остаток этого, следующий успеет
        // приехать: 8 КБ через IN это около двадцати пяти миллисекунд, а
        // блок с флешки - семь.
        if (lba - base >= size / 2u && base + 2u * size <= st.sectors && block_find(mi, base + size) == kBlocksPerMedium) {
            s_prefetch_base[mi]       = base + size;
            s_prefetch_background[mi] = background;
        }
        return true;
    }
    return read_sector(m, lba, dst, background, side);
}
} // namespace

void storage_set_emulator_medium(SdOwner owner, hal::Medium m) {
    const uint8_t i = static_cast<uint8_t>(owner);
    if (i < kSdOwnerCount) s_emulator_medium[i] = m;
}

hal::Medium storage_emulator_medium(SdOwner owner) {
    return medium_of(owner);
}

// Из снимка: его читают опрос Z-Controller и сверка на каждом проходе цикла
// Core1, а числа меняются считанные разы за работу.
const hal::MediaState& SOUNDSINTH_HOT_PATH(storage_emulator_state)(SdOwner owner) {
    return hal::media_state(medium_of(owner));
}

namespace {
// Заказ одного носителя. true - блок читался (удачно или нет): за вызов
// одно обращение к носителю.
SOUNDSINTH_NOINLINE bool prefetch_medium(uint32_t mi) {
    const uint32_t base = s_prefetch_base[mi];
    const hal::Medium m = static_cast<hal::Medium>(mi);
    // Занятый носитель: заказ ждёт, а не снимается вложенным шагом.
    if (base == kNoPrefetch || hal::media_busy(m)) return false;
    s_prefetch_base[mi] = kNoPrefetch;
    const uint32_t size = block_size(m);
    if (size == 0 || !hal::media_state(m).present) return false;
    // Сначала пропуск хоста, потом проверка: хост в пропуске мог прочитать
    // этот же блок, и второе наполнение положило бы его в два слота - запись
    // правит один, чтение попадает в другой.
    if (s_prefetch_background[mi]) yield_to_host();
    if (block_find(mi, base) != kBlocksPerMedium) return false; // успели прочитать обычным путём
    if (block_fill(base, m, size)) ++s_prefetch_fills;
    return true;
}
} // namespace

void storage_prefetch_step() {
    if (s_block_buf == nullptr) return;
    follow_media_generation();
    // По одному заказу за проход и по кругу носителей: оба читают подряд, и
    // отдавать предпочтение одному не за что.
    for (uint32_t mi = 0; mi < hal::kMediumCount; ++mi) {
        if (prefetch_medium(mi)) return;
    }
}

void storage_prefetch_step_board() {
    if (s_block_buf == nullptr) return;
    follow_media_generation();
    prefetch_medium(medium_index(kBoardMedium));
}

bool SOUNDSINTH_HOT_PATH(storage_emulator_read)(SdOwner owner, uint32_t lba, uint8_t* dst) {
    return read_from(medium_of(owner), lba, dst, false, stat_side_of(owner));
}

void storage_on_sector_written(SectorWrittenFn fn) {
    s_sector_written = fn;
}

void storage_set_host_yield(util::ServiceFn fn, void* user) {
    s_host_yield_user = user;
    s_host_yield      = fn;
}

namespace {
// Запись насквозь, общая для платы и эмуляторов.
SOUNDSINTH_NOINLINE bool write_to(hal::Medium m, uint32_t lba, const uint8_t* src) {
    follow_media_generation();
    if (src == nullptr || !hal::media_state(m).present) return false;

    // Блок ищется после записи: её ожидание обслуживает шину, и упреждение
    // за это время могло занять слот другим блоком.
    const bool ok = hal::media_write(m, lba, src);
    if (s_sector_written != nullptr) s_sector_written(m, lba);
    uint8_t* in_block = nullptr;
    Block* const b    = block_with(lba, m, &in_block);
    if (!ok) {
        // Что на носителе после неудачной записи - неизвестно, строка и
        // блок с сектором выбрасываются: лучше перечитать.
        cache_drop_line(lba, m);
        if (b != nullptr) b->valid = false;
        return false;
    }

    // Строка и блок обновляются, а не выбрасываются: записанное тут же
    // перечитывают - FatFs правит каталог и таблицу размещения по
    // прочитанному, хост перечитывает только что записанное.
    cache_put(lba, m, src);
    if (b != nullptr) std::memcpy(writable(in_block, hal::kSectorBytes), src, hal::kSectorBytes);
    return true;
}
} // namespace

bool SOUNDSINTH_HOT_PATH(storage_tool_read)(hal::Medium m, uint32_t lba, uint8_t* dst) {
    return read_from(m, lba, dst, true, kStatBoard);
}

bool storage_tool_write(hal::Medium m, uint32_t lba, const uint8_t* src) {
    ++s_changes[static_cast<uint8_t>(m)];
    return write_to(m, lba, src);
}

bool storage_tool_read_run(hal::Medium m, uint32_t lba, uint32_t count, uint8_t* dst) {
    follow_media_generation();
    const hal::MediaState& st = hal::media_state(m);
    if (dst == nullptr || !st.present || lba >= st.sectors || count > st.sectors - lba) return false;
    return hal::media_read_run(m, lba, count, dst);
}

bool storage_image_write(hal::Medium m, uint32_t lba, const uint8_t* src) {
    return write_to(m, lba, src);
}

uint32_t storage_changes(hal::Medium m) {
    return s_changes[static_cast<uint8_t>(m)];
}

namespace {
// Носитель - в самом указателе user, как у diskio.
hal::Medium tool_medium(void* user) {
    return static_cast<hal::Medium>(reinterpret_cast<uintptr_t>(user));
}
bool tool_rd(void* user, uint32_t lba, uint8_t* dst) {
    return storage_tool_read(tool_medium(user), lba, dst);
}
bool tool_wr(void* user, uint32_t lba, const uint8_t* src) {
    return storage_tool_write(tool_medium(user), lba, src);
}
bool tool_run(void* user, uint32_t lba, uint32_t count, uint8_t* dst) {
    return storage_tool_read_run(tool_medium(user), lba, count, dst);
}
} // namespace

hal::SectorIo storage_tool_io(hal::Medium m) {
    return hal::SectorIo{&tool_rd, &tool_wr, reinterpret_cast<void*>(static_cast<uintptr_t>(m)), &tool_run};
}

bool storage_write(SdOwner owner, uint32_t lba, const uint8_t* src) {
    // Носитель тот же, что у чтения этого хозяина: иначе машина
    // пишет на одну сторону, а перечитывает с другой.
    const hal::Medium m = medium_of(owner);
    ++s_changes[static_cast<uint8_t>(m)];
    return write_to(m, lba, src);
}

bool SOUNDSINTH_HOT_PATH(storage_claim_writer)(SdOwner owner) {
    std::atomic<uint8_t>& w = s_writer[static_cast<uint8_t>(medium_of(owner))];
    const auto who          = static_cast<uint8_t>(owner);
    auto expected           = static_cast<uint8_t>(SdOwner::None);
    if (w.compare_exchange_strong(expected, who, std::memory_order_relaxed)) return true;
    if (expected == who) return true;
    s_writes_denied.fetch_add(1, std::memory_order_relaxed);
    return false;
}

void storage_release_writers() {
    for (std::atomic<uint8_t>& w : s_writer) {
        w.store(static_cast<uint8_t>(SdOwner::None), std::memory_order_relaxed);
    }
}

SdOwner storage_writer(hal::Medium m) {
    return static_cast<SdOwner>(s_writer[static_cast<uint8_t>(m)].load(std::memory_order_relaxed));
}

uint32_t storage_writes_denied() {
    return s_writes_denied.load(std::memory_order_relaxed);
}

void storage_log_health() {
    hal::media_log_health();
    // Строка печатается, только когда к носителю вообще ходили.
    uint32_t total = 0;
    for (uint8_t i = 0; i < kStatSides; ++i) {
        total += s_hits[i] + s_misses[i];
    }
    if (total == 0) return;
    debug_logf("storage: sector cache (hit/miss): board %" PRIu32 "/%" PRIu32 ", divmmc %" PRIu32 "/%" PRIu32 ", zctrl %" PRIu32 "/%" PRIu32
               ", divmmc2 %" PRIu32 "/%" PRIu32 "\n",
               s_hits[kStatBoard], s_misses[kStatBoard], s_hits[stat_side_of(SdOwner::DivMmc)], s_misses[stat_side_of(SdOwner::DivMmc)],
               s_hits[stat_side_of(SdOwner::ZController)], s_misses[stat_side_of(SdOwner::ZController)], s_hits[stat_side_of(SdOwner::DivMmc2)],
               s_misses[stat_side_of(SdOwner::DivMmc2)]);
    // Блочное упреждение: сколько секторов отдано из блока, сколько блоков
    // наполнено и сколько из них - заранее, а не по промаху. Наполнено
    // заранее много - значит хост за сектором не ждал.
    if (s_block_fills != 0) {
        debug_logf("storage: blocks: served from block %" PRIu32 ", filled %" PRIu32 " (of them ahead %" PRIu32 ")\n", s_block_hits, s_block_fills,
                   s_prefetch_fills);
    }
}

// --- Самопроверка при старте ---

namespace {

constexpr uint32_t kSectorsPerMb = 1024u * 1024u / hal::kSectorBytes;

void log_partitions(const uint8_t* sector) {
    debug_log("\nboot: partitions:");
    bool any = false;
    for (uint8_t i = 0; i < kMbrPartitionCount; ++i) {
        const uint8_t* e   = &sector[kMbrPartitionTable + i * kMbrEntryBytes];
        const uint8_t type = e[kMbrEntryType];
        if (type == 0) continue;
        any = true;
        debug_logf(" [%u] type 0x%02X, from sector %" PRIu32 ", %" PRIu32 " MB;", static_cast<unsigned>(i), static_cast<unsigned>(type),
                   util::le32(e + kMbrEntryFirstSector), util::le32(e + kMbrEntrySectorCount) / kSectorsPerMb);
    }
    if (any) return;
    debug_log(" TABLE EMPTY -- card is not partitioned");
    // Суперфлоппи: файловая система с нулевого сектора, без таблицы
    // разделов. В начале команда перехода.
    if (is_fat_boot_sector(sector)) debug_log(" (but looks like a FAT boot sector)");
}

} // namespace

bool storage_boot_check(uint8_t* sector) {
    const bool ok = storage_init();
    debug_logf("boot: storage_init %s", ok ? "PASS" : "FAIL");
    if (!ok) return false;
    const bool rd = sector != nullptr && read_from(kBoardMedium, 0, sector, false, kStatBoard);
    debug_logf(" (%" PRIu32 " MB, sector 0 %s)", storage_sector_count() / kSectorsPerMb,
               !rd ? "unreadable" : (signed_55aa(sector) ? "0x55AA" : "no signature"));
    if (rd) log_partitions(sector);
    return true;
}

} // namespace devices::storage
