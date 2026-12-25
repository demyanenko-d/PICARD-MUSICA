// SPDX-License-Identifier: MIT
#include "machine/nav/nav.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>

#include "util/fnv1a.h"
#include "util/le_bytes.h"

#include "devices/bdi/disk.h"
#include "devices/bdi/vg93.h"

namespace machine::nav {

using devices::bdi::kDrives;
using devices::bdi::kFileSectors;
using devices::bdi::kSetFiles;
namespace bdi = devices::bdi;
using devices::bdi::kSetSectors;
using devices::bdi::set_sectors;
using util::put_le16;
namespace pg = page;

// Секторов TR-DOS (256 байт) на килобайт.
constexpr uint32_t kSectorsPerKb = 4;

namespace {

constexpr uint32_t kMagic        = 0x5641424e;  // "NBAV"
constexpr uint32_t kSumSeed      = 0x9e3779b9u; // своя затравка суммы: смена сбросит память навигатора в PSRAM
constexpr const char* kVolName[] = {"SD", "USB", "WIFI"};
static_assert(sizeof(kVolName) / sizeof(kVolName[0]) == kVolumes, "a name per volume");
static_assert(static_cast<uint32_t>(Kind::Image) == page::kKindImage && static_cast<uint32_t>(Kind::RecentImage) > page::kKindImage,
              "images sort last in Kind");
static_assert(static_cast<uint32_t>(Kind::File) == page::kKindFile && static_cast<uint32_t>(Kind::Entry) == page::kKindEntry,
              "the ROM marks only files and runs entries");

// Имя в w знаков: у файла расширение до 4 знаков прописными (и кириллица), вплотную к правому
// краю; имя длиннее места - на знак короче и ~. Каталог - без расширения.
void fit(char* out, size_t w, const char* name, bool dir) {
    const size_t len = std::strlen(name);
    const char* dot  = dir ? nullptr : std::strrchr(name, '.');
    if (dot == name) dot = nullptr;
    const size_t base = dot != nullptr ? static_cast<size_t>(dot - name) : len;
    const size_t room = dot != nullptr ? w - 4 : w;
    size_t n          = base > room ? room - 1 : base;
    std::memcpy(out, name, n);
    if (base > room) out[n++] = '~';
    if (dot != nullptr) {
        std::memset(out + n, ' ', w - n);
        const size_t e = std::strlen(dot + 1) < 4 ? std::strlen(dot + 1) : 4;
        for (size_t k = 0; k < e; k++) {
            out[w - e + k] = static_cast<char>(fold(static_cast<uint8_t>(dot[1 + k])));
        }
        n = w;
    }
    out[n] = 0;
}

uint32_t sum_of(const Memory& m) {
    return util::fnv1a(kSumSeed, reinterpret_cast<const uint8_t*>(&m), offsetof(Memory, sum));
}

bool before(const Item& a, const Item& b) {
    if ((a.kind == Kind::Dir) != (b.kind == Kind::Dir)) return a.kind == Kind::Dir;
    for (int i = 0; i < kNameBytes; i++) {
        const uint8_t x = fold(static_cast<uint8_t>(a.name[i])), y = fold(static_cast<uint8_t>(b.name[i]));
        if (x != y) return x < y;
        if (x == 0) return false;
    }
    return false;
}

// Путь + "/" + имя; false - не помещается.
bool join(char* path, const char* name) {
    const size_t len = std::strlen(path), add = std::strlen(name);
    const size_t at = len > 1 ? len + 1 : len;
    if (at + add + 1 > static_cast<size_t>(kPathBytes)) return false;
    path[len] = '/';
    std::memcpy(path + at, name, add + 1);
    return true;
}

// Страница: заголовок, вставленные образы, окно строк с first.
void render(const Navigator& nv, const Place& picked, uint8_t* page, uint32_t first, uint8_t port_7ffd, const Board& board) {
    std::memcpy(page + pg::kMagic, pg::kMagicBytes, sizeof(pg::kMagicBytes));
    const auto count    = static_cast<uint32_t>(nv.count());
    page[pg::kLevel]    = static_cast<uint8_t>(nv.level());
    page[pg::kPort7ffd] = port_7ffd;
    page[pg::kBank]     = 0;
    put_le16(page + pg::kCount, count);
    put_le16(page + pg::kFirst, first);
    put_le16(page + pg::kCursor, static_cast<uint32_t>(nv.cursor()));
    put_le16(page + pg::kMarked, static_cast<uint32_t>(nv.marked()));
    put_le16(page + pg::kMarkedKb, (nv.marked_sectors() + kSectorsPerKb - 1u) / kSectorsPerKb);
    page[pg::kFlags]  = board.flags();
    char* const title = reinterpret_cast<char*>(page + pg::kTitle);
    switch (nv.level()) {
        case pg::Level::Top:
            cut(title, pg::kTitleBytes, {"BETA DISK"});
            break;
        case pg::Level::Recent:
            cut(title, pg::kTitleBytes, {"RECENT"});
            break;
        case pg::Level::Dir:
            cut(title, pg::kTitleBytes, {kVolName[nv.where().vol], ":", nv.where().path});
            break;
        case pg::Level::Files:
            cut(title, pg::kTitleBytes, {kVolName[nv.files_image().vol], ":", nv.files_image().path});
    }
    fit(reinterpret_cast<char*>(page + pg::kPicked), pg::kPickedBytes - 1, base_name(picked.path), false);
    page[pg::kDriveRw] = 0;
    for (int d = 0; d < kDrives; d++) {
        cut(reinterpret_cast<char*>(page + pg::kDrives + d * pg::kDriveNameBytes), pg::kDriveNameBytes, {board.drive_name(d)});
        if (board.writable(d)) page[pg::kDriveRw] = static_cast<uint8_t>(page[pg::kDriveRw] | (1u << d));
    }
    for (uint32_t r = 0; r < pg::kRowCount; r++) {
        uint8_t* const row = page + pg::kRows + r * pg::kRowBytes;
        std::memset(row, 0, pg::kRowBytes);
        if (first + r >= count) continue;
        const Item& it   = nv.item(static_cast<int>(first + r));
        row[0]           = static_cast<uint8_t>(static_cast<uint8_t>(it.kind) | (it.enabled ? 0 : pg::kRowLockedBit) | (it.marked ? pg::kRowMarkedBit : 0));
        char* const text = reinterpret_cast<char*>(row + 1);
        if (it.kind == Kind::Dir) {
            fit(text, pg::kRowDirText, it.name, true);
        } else if (it.kind >= Kind::Image) {
            fit(text, pg::kRowText, it.name, it.kind == Kind::Entry);
        } else {
            cut(text, pg::kRowText + 1u, {it.name});
        }
    }
}

// Кусок i запуска файла: данные в N1, место и 7FFD - в страницу; с куска 0 -
// разбор файла, после последнего - регистры.
pg::Result run(Navigator& nv, const Place& file, uint32_t i, uint8_t* page, uint8_t port_7ffd, const Board& board) {
    RunPlan& plan = nv.plan();
    if (i == 0 && !plan.basic()) {
        uint8_t head[kRunHead]{}, tail[4]{};
        const int32_t size = board.read(file, 0, nullptr, 0);
        if (size < 0) return pg::Fail;
        const RunKind kind = run_kind(base_name(file.path), static_cast<uint32_t>(size));
        const uint32_t n   = static_cast<uint32_t>(size) < kRunHead ? static_cast<uint32_t>(size) : kRunHead;
        if (board.read(file, 0, head, n) < 0) return pg::Fail;
        if (kind == RunKind::Sna128 && board.read(file, kSna48Bytes, tail, sizeof(tail)) < 0) return pg::Fail;
        if (const pg::Result r = plan.open(kind, head, tail, static_cast<uint32_t>(size), port_7ffd); r != pg::Ok) return r;
    }
    if (static_cast<int>(i) >= plan.chunks()) return pg::Fail;
    const RunChunk c    = plan.chunk(static_cast<int>(i));
    uint8_t* const data = board.data() + pg::kRunData;
    if (c.from == RunSrc::File) {
        if (board.read(file, c.src, data, c.len) < 0) return pg::Fail;
    } else {
        plan.fill(c, data);
    }
    page[pg::kRunPort] = c.port;
    put_le16(page + pg::kRunDest, c.dest);
    put_le16(page + pg::kRunLen, c.len);
    if (static_cast<int>(i) + 1 < plan.chunks()) return pg::Ok;
    plan.regs(page + pg::kRunRegs);
    return pg::Last;
}

// Программа i каталога образа: план, затем образ - в A; эмулятор EXT BDI
// включается.
pg::Result start_basic(Navigator& nv, int i, uint8_t port_7ffd, const Board& board) {
    char name[bdi::kEntryNameBytes + 1]{};
    int n = bdi::kEntryNameBytes;
    while (n > 0 && nv.item(i).name[n - 1] == ' ') {
        n--;
    }
    std::memcpy(name, nv.item(i).name, static_cast<size_t>(n));
    if (const pg::Result r = nv.plan().open_basic(name, port_7ffd); r != pg::Ok) return r;
    const Place& image = nv.files_image();
    if (!board.mount(0, image, nv.files_read_only())) return pg::Fail;
    nv.remember(image);
    if ((board.flags() & (pg::kFlagExt | pg::kFlagEmuOn)) == pg::kFlagExt && board.switch_emulator(true) != pg::Ok) return pg::Fail;
    return pg::Program;
}

// Вход в пункт index: каталог, образ, программа или бейсик из каталога образа.
pg::Result command_enter(Navigator& nv, Place& picked, uint32_t index, uint8_t port_7ffd, const Board& board) {
    switch (nv.enter(static_cast<int>(index), picked)) {
        case Pick::Moved:
            return pg::Moved;
        case Pick::Image:
            return pg::Image;
        case Pick::Program:
            nv.plan().clear();
            return pg::Program;
        case Pick::Basic: {
            const bool pick    = nv.picking();
            const pg::Result r = start_basic(nv, static_cast<int>(index), port_7ffd, board);
            if (pick) nv.back();
            return r;
        }
        default:
            return pg::Fail;
    }
}

// Каталог образа picked; с kArgRunBit - сразу запуск: boot или единственная
// программа, несколько - выбор (в списке только программы).
pg::Result command_files(Navigator& nv, Place& picked, uint8_t arg, uint8_t port_7ffd, const Board& board) {
    if (!nv.show_files(picked, (arg & pg::kArgReadOnlyBit) != 0, board.read)) return pg::Fail;
    if ((arg & pg::kArgRunBit) == 0) return pg::Moved;
    const int i = nv.autorun();
    if (i == Navigator::kAutorunSeveral) {
        nv.keep_programs();
        return pg::Choose;
    }
    const pg::Result r = i != Navigator::kAutorunNone ? start_basic(nv, i, port_7ffd, board) : pg::NoBasic;
    nv.back();
    return r;
}

// Набор образов на диск drive из отмеченных; отметок нет - из файла под
// курсором (index). Курсор - на файле, который не открылся.
pg::Result command_mount_set(Navigator& nv, uint32_t index, int drive, const Board& board) {
    const bool one = nv.marked() == 0;
    if (one) {
        if (const pg::Result r = nv.mark(static_cast<int>(index)); r != pg::Ok) return r;
    }
    int bad            = static_cast<int>(index);
    const pg::Result r = board.mount_set(drive, nv, bad);
    if (r == pg::Ok || one) nv.unmark();
    nv.point(bad);
    return r;
}

pg::Result command(Navigator& nv, Place& picked, uint8_t* page, uint32_t& first, uint8_t port_7ffd, const Board& board) {
    const uint32_t index = util::le16(page + pg::kArgLo);
    const int drive      = page[pg::kArgDrive] & pg::kArgDriveMask;
    switch (page[pg::kCmd]) {
        case pg::Open:
            nv.open();
            return pg::Moved;
        case pg::Window:
            first = index;
            return pg::Ok;
        case pg::Enter:
            return command_enter(nv, picked, index, port_7ffd, board);
        case pg::Back:
            nv.back();
            return pg::Moved;
        case pg::Mount:
            if (!board.mount(drive, picked, (page[pg::kArgDrive] & pg::kArgReadOnlyBit) != 0)) return pg::Fail;
            nv.remember(picked);
            return pg::Ok;
        case pg::Eject:
            return board.eject(drive) ? pg::Ok : pg::Fail;
        case pg::Mark:
            return nv.mark(static_cast<int>(index));
        case pg::Unmark:
            nv.unmark();
            return pg::Ok;
        case pg::Emulator:
            return board.switch_emulator((page[pg::kArgDrive] & pg::kArgEmulatorOnBit) != 0);
        case pg::Run: {
            const pg::Result r = run(nv, picked, index, page, port_7ffd, board);
            if (r == pg::Last && board.program_started != nullptr) board.program_started();
            return r;
        }
        case pg::Files:
            return command_files(nv, picked, page[pg::kArgDrive], port_7ffd, board);
        case pg::MountSet:
            return command_mount_set(nv, index, drive, board);
        default:
            return pg::Ok;
    }
}

} // namespace

void serve(Navigator& nv, Place& picked, uint8_t* page, uint8_t port_7ffd, const Board& board) {
    if (page[pg::kReq] == page[pg::kAck]) return;
    uint32_t first       = util::le16(page + pg::kFirst);
    const uint8_t result = command(nv, picked, page, first, port_7ffd, board);
    render(nv, picked, page, result == pg::Moved || result == pg::Choose ? 0 : first, port_7ffd, board);
    page[pg::kResult] = result;
    std::atomic_signal_fence(std::memory_order_release);
    page[pg::kAck] = page[pg::kReq];
}

void Navigator::init(Item* items, int cap, Memory* mem, const Media& media) {
    items_ = items;
    cap_   = cap;
    mem_   = mem;
    media_ = media;
    if (mem_->magic != kMagic || mem_->sum != sum_of(*mem_) || mem_->recent_count > kRecent) {
        std::memset(mem_, 0, sizeof(Memory));
        mem_->magic = kMagic;
        save();
    }
}

void Navigator::save() {
    mem_->sum = sum_of(*mem_);
}

// Единственный пункт верхнего уровня, в который можно войти.
bool Navigator::single_top(int& idx) const {
    int n = 0;
    for (int i = 0; i < count_; i++) {
        if (items_[i].enabled) {
            idx = i;
            n++;
        }
    }
    return n == 1;
}

// Список пуст, курсор в начале, отметок нет.
void Navigator::clear() {
    count_       = 0;
    cursor_      = 0;
    marked_      = 0;
    marked_secs_ = 0;
}

// Первый пункт списка - выход на уровень выше.
void Navigator::up_item() {
    clear();
    items_[count_++] = make_item(Kind::Dir, 0, true);
    cut(items_[0].name, kNameBytes, {kUp});
}

void Navigator::cursor_to(Kind kind, const char* name) {
    for (int i = 0; i < count_; i++) {
        if (items_[i].kind == kind && std::strcmp(items_[i].name, name) == 0) {
            cursor_ = i;
            return;
        }
    }
}

void Navigator::show_top() {
    level_ = page::Level::Top;
    clear();
    for (uint8_t v = 0; v < kVolumes && count_ < cap_; v++) {
        Item& it = items_[count_++];
        it       = make_item(Kind::Volume, v, v != kVolWifi && media_.present(v));
        cut(it.name, kNameBytes, {kVolName[v]});
    }
    if (count_ < cap_) {
        Item& it = items_[count_++];
        it       = make_item(Kind::Recent, 0, mem_->recent_count != 0);
        cut(it.name, kNameBytes, {"RECENT"});
    }
}

bool Navigator::show(const Place& p) {
    if (p.vol >= kVolumes || p.vol == kVolWifi || !media_.present(p.vol)) return false;
    const int n = media_.list(p.vol, p.path, items_ + 1, cap_ - 1);
    if (n < 0) return false;
    std::sort(items_ + 1, items_ + 1 + n, before);
    up_item();
    count_ += n;
    level_  = page::Level::Dir;
    at_     = p;
    return true;
}

// Строка RECENT с номером k - образ mem_->recent[k - 1]: список строится
// заново после каждой перестановки recent.
void Navigator::show_recent() {
    level_ = page::Level::Recent;
    up_item();
    for (int k = 0; k < mem_->recent_count && count_ < cap_; k++) {
        Item& r = items_[count_++];
        r       = make_item(Kind::RecentImage, mem_->recent[k].vol, true);
        cut(r.name, kNameBytes, {base_name(mem_->recent[k].path)});
    }
}

void Navigator::open() {
    if (mem_->last.path[0] != 0 && show(mem_->last)) return;
    show_top();
    int only = 0;
    if (single_top(only)) {
        Place picked;
        enter(only, picked);
    }
}

Pick Navigator::enter(int i, Place& picked) {
    if (i < 0 || i >= count_) return Pick::None;
    const Item it = items_[i];
    switch (it.kind) {
        case Kind::Volume: {
            if (!it.enabled) return Pick::None;
            Place p{it.vol, "/"};
            if (!show(p)) return Pick::None;
            break;
        }
        case Kind::Recent:
            if (!it.enabled) return Pick::None;
            show_recent();
            break;
        case Kind::Dir: {
            if (std::strcmp(it.name, kUp) == 0) {
                back();
                return Pick::Moved;
            }
            Place p = at_;
            if (!join(p.path, it.name) || !show(p)) return Pick::None;
            break;
        }
        case Kind::Image:
            picked = at_;
            return join(picked.path, it.name) ? Pick::Image : Pick::None;
        case Kind::RecentImage:
            picked = mem_->recent[i - 1];
            return Pick::Image;
        case Kind::File:
            if (run_kind(it.name, it.size) == RunKind::None) return Pick::None;
            picked = at_;
            return join(picked.path, it.name) ? Pick::Program : Pick::None;
        case Kind::Entry:
            return it.enabled ? Pick::Basic : Pick::None;
    }
    if (level_ == page::Level::Dir) {
        mem_->last = at_;
        save();
    }
    return Pick::Moved;
}

// Каталог образа TR-DOS: у TRD - 8 секторов по 16 записей в 16 байт, у SCL -
// "SINCLAIR", число файлов, записи по 14 байт. Запись: имя 8, тип, ...;
// имя с 0 - конец каталога, с 1 - файл удалён.
bool Navigator::show_files(const Place& image, bool read_only, ReadFn read) {
    uint8_t buf[256];
    if (read(image, 0, buf, bdi::kSclFiles + 1u) < 0) return false;
    // Образ читается: back вернёт туда, откуда вошли.
    from_                = level_;
    const bool scl       = std::memcmp(buf, bdi::kSclSignature, bdi::kSclFiles) == 0;
    const uint32_t files = scl ? buf[bdi::kSclFiles] : kSetFiles;
    const uint32_t bytes = scl ? bdi::kSclEntryBytes : bdi::kTrdEntryBytes;
    const uint32_t base  = scl ? bdi::kSclFiles + 1u : 0u;
    const uint32_t per   = sizeof(buf) / bytes;
    image_               = image;
    files_ro_            = read_only;
    picking_             = false;
    up_item();
    level_ = page::Level::Files;
    for (uint32_t k = 0; k < files && count_ < cap_; k++) {
        if (k % per == 0 && read(image, base + k * bytes, buf, per * bytes) < 0) {
            leave_files();
            return false;
        }
        const uint8_t* const e = buf + (k % per) * bytes;
        if (e[0] == bdi::kEntryEnd) break;
        if (e[0] == bdi::kEntryDeleted) continue;
        // Программа - бейсик с именем, которое пишется в кавычках.
        bool basic = e[bdi::kEntryType] == 'B';
        for (uint32_t c = 0; c < bdi::kEntryNameBytes; c++) {
            if (e[c] < ' ' || e[c] == '"') basic = false;
        }
        Item& it = items_[count_++];
        it       = make_item(Kind::Entry, 0, basic);
        std::memcpy(it.name, e, bdi::kEntryNameBytes);
        it.name[bdi::kEntryNameBytes]      = ' ';
        it.name[bdi::kEntryNameBytes + 1u] = static_cast<char>(e[bdi::kEntryType] >= ' ' ? e[bdi::kEntryType] : '?');
    }
    return true;
}

int Navigator::autorun() const {
    int only = kAutorunNone;
    int n    = 0;
    for (int i = 1; i < count_; i++) {
        const Item& it = items_[i];
        if (it.kind != Kind::Entry || !it.enabled) continue;
        if (std::memcmp(it.name, "boot    ", 8) == 0) return i;
        only = i;
        n++;
    }
    return n > 1 ? kAutorunSeveral : only;
}

void Navigator::keep_programs() {
    int n = 0;
    for (int i = 0; i < count_; i++) {
        if (items_[i].kind == Kind::Entry && items_[i].enabled) items_[n++] = items_[i];
    }
    count_   = n;
    cursor_  = 0;
    picking_ = true;
}

// Из каталога образа - туда, откуда вошли, курсор на образе.
void Navigator::leave_files() {
    const char* const name = base_name(image_.path);
    if (from_ == page::Level::Recent) {
        // Имена в RECENT повторяются (один образ из разных каталогов) -
        // курсор по месту: пункт k + 1 - recent[k].
        show_recent();
        for (int k = 0; k < mem_->recent_count && k + 1 < count_; k++) {
            if (mem_->recent[k].vol == image_.vol && std::strcmp(mem_->recent[k].path, image_.path) == 0) {
                cursor_ = k + 1;
                return;
            }
        }
        cursor_to(Kind::RecentImage, name);
    } else if (show(at_)) {
        cursor_to(Kind::Image, name);
    } else {
        show_top();
    }
}

void Navigator::back() {
    if (level_ == page::Level::Top) return;
    if (level_ == page::Level::Files) {
        leave_files();
        return;
    }
    const Place from  = at_;
    char* const slash = std::strrchr(at_.path, '/');
    if (level_ == page::Level::Recent || slash == nullptr || std::strcmp(at_.path, "/") == 0) {
        const bool recent = level_ == page::Level::Recent;
        show_top();
        cursor_to(recent ? Kind::Recent : Kind::Volume, recent ? "RECENT" : kVolName[from.vol]);
        return;
    }
    Place up = at_;
    if (slash == at_.path) {
        up.path[1] = 0;
    } else {
        up.path[slash - at_.path] = 0;
    }
    if (!show(up)) {
        show_top();
        return;
    }
    cursor_to(Kind::Dir, base_name(from.path));
    mem_->last = at_;
    save();
}

page::Result Navigator::mark(int i) {
    if (i < 0 || i >= count_ || items_[i].kind != Kind::File) return pg::Fail;
    Item& it            = items_[i];
    const uint32_t secs = set_sectors(it.name, it.size);
    if (it.marked) {
        marked_--;
        marked_secs_ -= secs;
    } else {
        if (secs == 0 || secs > kFileSectors) return pg::TooLong;
        if (marked_ == static_cast<int>(kSetFiles)) return pg::TooMany;
        if (marked_secs_ + secs > kSetSectors) return pg::NoRoom;
        marked_++;
        marked_secs_ += secs;
    }
    it.marked = !it.marked;
    return pg::Ok;
}

void Navigator::unmark() {
    for (int i = 0; i < count_; i++) {
        items_[i].marked = false;
    }
    marked_      = 0;
    marked_secs_ = 0;
}

void Navigator::remember(const Place& image) {
    int n = mem_->recent_count;
    for (int k = 0; k < n; k++) {
        if (mem_->recent[k].vol == image.vol && std::strcmp(mem_->recent[k].path, image.path) == 0) {
            std::memmove(&mem_->recent[k], &mem_->recent[k + 1], sizeof(Place) * static_cast<size_t>(n - 1 - k));
            n--;
            break;
        }
    }
    if (n == kRecent) n--;
    std::memmove(&mem_->recent[1], &mem_->recent[0], sizeof(Place) * static_cast<size_t>(n));
    mem_->recent[0]    = image;
    mem_->recent_count = static_cast<uint8_t>(n + 1);
    save();
    if (level_ == page::Level::Recent) show_recent();
}

} // namespace machine::nav
