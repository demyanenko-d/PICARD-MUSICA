// SPDX-License-Identifier: MIT
// Диск Beta Disk: дорожка MFM и образ на носителе.
#include "devices/bdi/disk.h"

#include <cstdio>
#include <cstring>

#include "util/single_writer.h"
namespace devices::bdi {

// --- Дорожка MFM ---

namespace {

struct CrcTab {
    uint16_t v[256];
};
constexpr CrcTab make_crc_tab() {
    CrcTab t{};
    for (unsigned i = 0; i < 256; i++) {
        auto r = static_cast<uint16_t>(i << 8);
        for (int k = 0; k < 8; k++) {
            r = static_cast<uint16_t>((r << 1) ^ ((r & 0x8000) != 0 ? 0x1021u : 0));
        }
        t.v[i] = r;
    }
    return t;
}
constexpr CrcTab kCrc = make_crc_tab();

} // namespace

uint16_t crc16(uint16_t crc, const uint8_t* p, size_t n) {
    while (n-- > 0) {
        crc = static_cast<uint16_t>((crc << 8) ^ kCrc.v[(crc >> 8) ^ *p++]);
    }
    return crc;
}

namespace {

// Пишет в обнулённую дорожку: разряды меток уже нули. Дорожка в PSRAM -
// куски memset и memcpy, а не по байту. cut - не поместилось.
struct Writer {
    Track& t;
    uint32_t p;
    bool cut = false;
    uint32_t room(uint32_t n) {
        if (n > kTrackLen - p) {
            cut = true;
            return kTrackLen - p;
        }
        return n;
    }
    void put(uint8_t v, bool m = false) {
        if (room(1) == 0) return;
        if (m) t.marks[p >> 3] = static_cast<uint8_t>(t.marks[p >> 3] | (1u << (p & 7)));
        t.data[p++] = v;
    }
    void run(uint8_t v, int n) {
        const uint32_t k = room(static_cast<uint32_t>(n));
        std::memset(t.data + p, v, k);
        p += k;
    }
    uint16_t field(uint16_t crc, const uint8_t* s, uint32_t n) {
        const uint32_t k = room(n);
        std::memcpy(t.data + p, s, k);
        p += k;
        return crc16(crc, s, n);
    }
    void crc(uint16_t v) {
        put(static_cast<uint8_t>(v >> 8));
        put(static_cast<uint8_t>(v));
    }
};

bool a1x3(const Track& t, uint32_t p) {
    for (uint32_t k = 0; k < 3; k++) {
        const uint32_t q = (p + k) % kTrackLen;
        if (!t.mark(q) || t.data[q] != kMfmA1) return false;
    }
    return true;
}

uint16_t crc_at(const Track& t, uint32_t p, uint32_t n, uint16_t crc) {
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t v = t.at(p + k);
        crc             = crc16(crc, &v, 1);
    }
    return crc;
}

bool crc_ok(const Track& t, uint32_t mark, uint32_t n) {
    const uint16_t crc = crc_at(t, mark, n + 1, crc16(kCrcInit, kA1x3, 3));
    return crc == static_cast<uint16_t>((t.at(mark + n + 1) << 8) | t.at(mark + n + 2));
}

} // namespace

void track_build(Track& t, const SectorSpec* s, int count, int gap3) {
    std::memset(&t, 0, sizeof t);
    Writer w{t, 0};
    w.run(kMfmGap, 80);
    w.run(0x00, 12);
    for (int i = 0; i < 3; i++) {
        w.put(kMfmC2, true);
    }
    w.put(kMfmIndexMark);
    w.run(kMfmGap, 50);
    // Таблицу заголовков пишет сборка: она знает, где что лежит.
    for (int i = 0; i < count; i++) {
        const uint8_t id[4] = {s[i].c, s[i].h, s[i].r, s[i].n};
        w.run(0x00, kSyncLen);
        TrackId d{static_cast<uint16_t>(w.p), kNoDam, s[i].c, s[i].h, s[i].r, s[i].n, 0, (s[i].bad_crc & kBadIdCrc) == 0, false};
        for (int k = 0; k < 3; k++) {
            w.put(kMfmA1, true);
        }
        uint8_t mark = kMfmIdMark;
        uint16_t crc = w.field(crc16(kCrcInit, kA1x3, 3), &mark, 1);
        crc          = w.field(crc, id, 4);
        w.crc(d.id_ok ? crc : static_cast<uint16_t>(~crc));
        w.run(kMfmGap, kGap2);
        if (s[i].data != nullptr) {
            w.run(0x00, kSyncLen);
            for (int k = 0; k < 3; k++) {
                w.put(kMfmA1, true);
            }
            mark      = s[i].deleted ? kMfmDeletedMark : kMfmDataMark;
            d.dam     = static_cast<uint16_t>(w.p);
            d.mark    = mark;
            d.data_ok = (s[i].bad_crc & kBadDataCrc) == 0;
            crc       = w.field(crc16(kCrcInit, kA1x3, 3), &mark, 1);
            crc       = w.field(crc, s[i].data, sector_len(s[i].n));
            w.crc(d.data_ok ? crc : static_cast<uint16_t>(~crc));
        }
        w.run(kMfmGap, gap3);
        if (t.nid < kTrackIds) t.id[t.nid++] = d;
    }
    w.run(kMfmGap, static_cast<int>(kTrackLen - w.p));
    // Не поместилось - что осталось от полей, решает разбор, как у Write Track.
    if (w.cut) track_index(t);
}

void track_index(Track& t) {
    t.nid = 0;
    for (uint32_t p = 0; p < kTrackLen && t.nid < kTrackIds; p++) {
        if (!a1x3(t, p) || (t.at(p + 3) & kMfmMarkMask) != kMfmIdMarks) continue;
        TrackId& d = t.id[t.nid++];
        d          = TrackId{static_cast<uint16_t>(p), kNoDam, t.at(p + 4), t.at(p + 5), t.at(p + 6), t.at(p + 7), 0, crc_ok(t, p + 3, 4), false};
        for (uint32_t q = p + kIdLen + kDamWindowMin; q <= p + kIdLen + kDamWindowMax; q++) {
            if ((t.at(q) & kMfmMarkMask) == kMfmDataMarks && a1x3(t, q - 3)) {
                d.dam     = static_cast<uint16_t>(q % kTrackLen);
                d.mark    = t.at(q);
                d.data_ok = crc_ok(t, q, sector_len(d.n));
                break;
            }
        }
        p += 3;
    }
}

// --- Образ на носителе ---

// Заказ пишется и при совпадении: шаг внутрь заказал другой цилиндр, шаг
// обратно до прохода цикла его отменяет - иначе цикл построит заказанный
// поверх дорожек, на которых стоит дисковод.
Track* MediaDisk::cylinder(int cyl) {
    want_.store(cyl, std::memory_order_release);
    return cyl_.load(std::memory_order_acquire) == cyl ? b_->tracks : nullptr;
}

// Записанная сторона - уже в дорожке цилиндра; в сектора её разбирает цикл.
void MediaDisk::written(int cyl, int side) {
    if (ro_ || cyl_.load(std::memory_order_acquire) != cyl) return;
    util::single_writer_add(writes_[side], 1u, std::memory_order_release);
}

namespace {

constexpr int kGap3Trd   = 54; // 16 секторов по 256 Б в оборот MFM
constexpr uint32_t kNone = 0xffffffffu;

// Каталог TR-DOS: запись о файле и служебный сектор 9 (дорожка 0).
constexpr uint32_t kDirEntryBytes   = 16;
constexpr uint32_t kFilesPerDirSec  = 16; // kSecBytes / kDirEntryBytes
constexpr uint32_t kEntryBytes      = 14; // имя 8, тип, начало 2, длина 2, секторов; дальше - место файла
constexpr uint32_t kEntryKey        = kEntryNameBytes + 1; // имя и тип: по ним TR-DOS ищет файл
constexpr uint32_t kEntryLength     = 11;                  // длина файла в байтах, два байта
constexpr uint32_t kEntrySectors    = 13;
constexpr uint32_t kEntrySector     = 14; // место файла: сектор, дорожка
constexpr uint32_t kEntryTrack      = 15;
constexpr uint32_t kInfoFreeSec     = 0xe1; // первый свободный: сектор, дорожка
constexpr uint32_t kInfoFreeTrk     = 0xe2;
constexpr uint32_t kInfoDiskType    = 0xe3; // 0x16 - 80 цилиндров, две стороны
constexpr uint32_t kInfoFiles       = 0xe4;
constexpr uint32_t kInfoFreeSecs    = 0xe5; // два байта
constexpr uint32_t kInfoTrdosId     = 0xe7; // 0x10 - признак TR-DOS
constexpr uint32_t kInfoUnused      = 0xea; // 9 пробелов
constexpr uint32_t kInfoLabel       = 0xf5; // 8 знаков
constexpr uint8_t kDiskType80Ds     = 0x16;
constexpr uint8_t kTrdosId          = 0x10;
constexpr uint32_t kInfoUnusedBytes = 9;
constexpr uint32_t kInfoLabelBytes  = 8;

// Знак имени TR-DOS: вне ASCII - '_'.
uint8_t name_char(char c) {
    return c >= 0x20 && c < 0x7f ? static_cast<uint8_t>(c) : '_';
}

} // namespace

// Буферы и чистое состояние; dir - каталог в памяти (SCL, набор).
void MediaDisk::setup(const hal::SectorIo& io, bool read_only, uint8_t* bufs, bool dir) {
    io_ = io;
    ro_ = read_only;
    b_  = reinterpret_cast<Bufs*>(bufs);
    std::memset(b_->slot_of, 0, kMaxSecs);
    std::memset(cells_of_, 0, sizeof(cells_of_));
    slots_used_ = cells_used_ = 0;
    nruns_ = pooled_ = 0;
    files_ = used_ = 0;
    cyls_          = kCyls;
    cyl_.store(-1, std::memory_order_relaxed);
    want_.store(-1, std::memory_order_relaxed);
    for (int side = 0; side < 2; side++) {
        writes_[side].store(0, std::memory_order_relaxed);
        settled_[side] = 0;
    }
    static_assert(kDirSec * kSecBytes >= kSetFiles * kDirEntryBytes + kSecBytes, "the catalog fits the directory sectors");
    for (uint32_t v = 0; dir && v < kDirSec; v++) { // каталог: 8 секторов по 16 файлов и сектор 9
        slot(v, true);
    }
}

bool MediaDisk::run(uint32_t first, uint32_t secs, uint32_t skip, uint32_t bytes, const hal::MediaExtent* ext, int extents) {
    if (nruns_ == kSetFiles || pooled_ + static_cast<uint32_t>(extents) > kPool) return false;
    b_->runs[nruns_++] = Run{first, secs, skip, bytes, static_cast<uint16_t>(pooled_), static_cast<uint16_t>(extents)};
    std::memcpy(b_->pool + pooled_, ext, sizeof(hal::MediaExtent) * static_cast<size_t>(extents));
    pooled_ += extents;
    return true;
}

// Имя и тип (9 байт) уже есть в каталоге.
bool MediaDisk::name_taken(const uint8_t* e) {
    for (uint32_t i = 0; i < files_; i++) {
        if (std::memcmp(slot(i / kFilesPerDirSec, false) + (i % kFilesPerDirSec) * kDirEntryBytes, e, kEntryKey) == 0) return true;
    }
    return false;
}

// Запись каталога: 14 байт, место файла - сразу за предыдущим. TR-DOS
// открывает первый файл с тем же именем и типом: длинные имена, обрезанные
// до 8 знаков, сливаются. Повтор получает счётчик в хвосте имени:
// Karbofos, Karbofo1, Karbofo2, ... Karbof10.
void MediaDisk::entry(const uint8_t* src) {
    uint8_t e[kEntryBytes];
    std::memcpy(e, src, kEntryBytes);
    size_t stem = kEntryNameBytes;
    while (stem > 0 && e[stem - 1] == ' ') {
        stem--;
    }
    for (unsigned n = 1; n < 1000 && name_taken(e); n++) {
        char num[4];
        const size_t digits = static_cast<size_t>(std::snprintf(num, sizeof(num), "%u", n));
        const size_t at     = stem < kEntryNameBytes - digits ? stem : kEntryNameBytes - digits;
        std::memcpy(e, src, kEntryNameBytes);
        std::memcpy(e + at, num, digits);
    }
    uint8_t* const d     = slot(files_ / kFilesPerDirSec, false) + (files_ % kFilesPerDirSec) * kDirEntryBytes;
    const uint32_t first = kSecPerTrack + used_;
    std::memcpy(d, e, kEntryBytes);
    d[kEntrySector]  = static_cast<uint8_t>(first % kSecPerTrack);
    d[kEntryTrack]   = static_cast<uint8_t>(first / kSecPerTrack);
    used_           += e[kEntrySectors];
    files_++;
}

void MediaDisk::seal() {
    const uint32_t end = kSecPerTrack + used_; // первый свободный сектор диска
    if (end > kCyls * kCylSecs) cyls_ = static_cast<int>((end + kCylSecs - 1) / kCylSecs);
    const uint32_t free_secs = static_cast<uint32_t>(cyls_) * kCylSecs - end;
    uint8_t* const info      = slot(kDirSec - 1, false); // дорожка 0, сектор 9
    info[kInfoFreeSec]       = static_cast<uint8_t>(end % kSecPerTrack);
    info[kInfoFreeTrk]       = static_cast<uint8_t>(end / kSecPerTrack);
    info[kInfoDiskType]      = kDiskType80Ds;
    info[kInfoFiles]         = static_cast<uint8_t>(files_);
    info[kInfoFreeSecs]      = static_cast<uint8_t>(free_secs);
    info[kInfoFreeSecs + 1]  = static_cast<uint8_t>(free_secs >> 8);
    info[kInfoTrdosId]       = kTrdosId;
    std::memset(info + kInfoUnused, ' ', kInfoUnusedBytes);
    std::memset(info + kInfoLabel, ' ', kInfoLabelBytes);
}

bool MediaDisk::open(ImageFormat fmt, const hal::SectorIo& io, const hal::MediaExtent* ext, int extents, uint32_t size, bool read_only, uint8_t* bufs) {
    if ((fmt != ImageFormat::Trd && fmt != ImageFormat::Scl) || extents <= 0 || extents > kMaxExtents) return false;
    setup(io, read_only, bufs, fmt == ImageFormat::Scl);
    if (fmt == ImageFormat::Trd) {
        const uint32_t secs = size / kSecBytes;
        if (size == 0 || size % kSecBytes != 0 || secs > kMaxSecs) return false;
        if (secs > kCyls * kCylSecs) cyls_ = static_cast<int>((secs + kCylSecs - 1) / kCylSecs);
        return run(0, secs, 0, size, ext, extents);
    }
    // SCL: заголовок "SINCLAIR", число файлов, по 14 байт на файл (имя 8,
    // тип, параметры 4, длина в секторах), затем данные подряд.
    run(kSecPerTrack, 0, 0, size, ext, extents);
    Run& r = b_->runs[0];
    uint8_t head[9];
    if (size < 9 || !file_bytes(r, 0, head, 9, false) || std::memcmp(head, kSclSignature, kSclFiles) != 0 || head[8] > kSetFiles) return false;
    for (uint32_t i = 0; i < head[8]; i++) {
        uint8_t e[kEntryBytes];
        if (!file_bytes(r, 9 + kEntryBytes * i, e, kEntryBytes, false)) return false;
        entry(e);
    }
    r.skip  = 9 + kEntryBytes * head[8];
    r.secs  = used_;
    r.bytes = used_ * kSecBytes;
    if (r.skip + r.bytes > size || used_ > kSetSectors) return false;
    seal();
    return true;
}

bool MediaDisk::open_set(const hal::SectorIo& io, uint8_t* bufs) {
    setup(io, true, bufs, true);
    return true;
}

bool MediaDisk::add(const char* name, uint32_t size, const uint8_t* head, const hal::MediaExtent* ext, int extents) {
    const bool hob      = hobeta(name, size);
    const uint32_t skip = hob ? kHobetaHead : 0;
    const uint32_t secs = set_sectors(name, size);
    if (secs == 0 || secs > kFileSectors || used_ + secs > kSetSectors || (hob && head == nullptr)) return false;
    if (!run(kSecPerTrack + used_, secs, skip, size - skip, ext, extents)) return false;
    uint8_t e[kEntryBytes] = {};
    if (hob) {
        std::memcpy(e, head, kEntrySectors); // имя, тип, начало, длина из заголовка Hobeta
    } else {
        const char* const dot = std::strrchr(name, '.');
        const size_t stem     = dot != nullptr ? static_cast<size_t>(dot - name) : std::strlen(name);
        for (size_t i = 0; i < kEntryNameBytes; i++) {
            e[i] = i < stem ? name_char(name[i]) : ' ';
        }
        e[kEntryType]       = dot != nullptr && dot[1] != 0 ? name_char(dot[1]) : 'C';
        e[kEntryLength]     = static_cast<uint8_t>(size);
        e[kEntryLength + 1] = static_cast<uint8_t>(size >> 8);
    }
    e[kEntrySectors] = static_cast<uint8_t>(secs);
    entry(e);
    return true;
}

bool MediaDisk::file_bytes(const Run& r, uint32_t off, uint8_t* buf, uint32_t len, bool write) {
    while (len != 0) {
        uint32_t fs = off / hal::kSectorBytes, lba = kNone;
        for (int i = 0; i < r.extents && lba == kNone; i++) {
            const hal::MediaExtent& e = b_->pool[r.ext + i];
            if (fs < e.sectors) {
                lba = e.lba + fs;
            } else {
                fs -= e.sectors;
            }
        }
        const uint32_t in = off % hal::kSectorBytes;
        const uint32_t n  = len < hal::kSectorBytes - in ? len : hal::kSectorBytes - in;
        if (lba == kNone || ((!write || n < hal::kSectorBytes) && !io_.read(io_.user, lba, b_->sector))) return false;
        if (write) {
            std::memcpy(b_->sector + in, buf, n);
            if (!io_.write(io_.user, lba, b_->sector)) return false;
        } else {
            std::memcpy(buf, b_->sector + in, n);
        }
        off += n;
        buf += n;
        len -= n;
    }
    return true;
}

// Сектор целиком внутри файла: за конец короткого TRD запись не идёт,
// машина получает ошибку записи.
bool MediaDisk::stores(int cyl, int side, uint8_t r) const {
    if (r == 0 || r > kSecPerTrack) return true;
    const uint32_t v   = disk_sector(cyl, side, r);
    const Run* const u = run_of(v);
    return u != nullptr && (v - u->first + 1u) * kSecBytes <= u->bytes;
}

// Сектор v из файла, чего в файлах нет - нули. false - носитель не отдал
// сектор: машина получит его с ошибкой CRC, а не нули под видом данных.
bool MediaDisk::read_sector(uint32_t v, uint8_t* dst) {
    std::memset(dst, 0, kSecBytes);
    const Run* const r = run_of(v);
    const uint32_t at  = r != nullptr ? (v - r->first) * kSecBytes : 0;
    if (r == nullptr || at >= r->bytes) return true;
    const uint32_t n = r->bytes - at < kSecBytes ? r->bytes - at : kSecBytes;
    if (file_bytes(*r, r->skip + at, dst, n, false)) return true;
    std::memset(dst, 0, kSecBytes);
    read_errors_++;
    return false;
}

// Заказан другой цилиндр: true - разбудить поток (дорожки нового готовы
// или поток вернулся на прежний и, может быть, уже ждёт).
bool MediaDisk::service() {
    const int cyl   = cyl_.load(std::memory_order_relaxed);
    const int want  = want_.load(std::memory_order_acquire);
    const bool next = want >= 0 && want != cyl;
    const bool move = next && release_cylinder(cyl);
    settle(cyl);
    flush_queue(cyl);
    if (move) load_cylinder(want);
    return next;
}

// Дорожки уходят под новый цилиндр: без цилиндра поток в них не пишет,
// записанное до этого разбирает settle. Поток успел вернуться на прежний
// цилиндр между чтением заказа и этой записью - дорожки остаются ему:
// false.
bool MediaDisk::release_cylinder(int cyl) {
    cyl_.store(-1, std::memory_order_release);
    if (want_.load(std::memory_order_acquire) != cyl) return true;
    cyl_.store(cyl, std::memory_order_release);
    return false;
}

// Очередь записи - в файл. Сектор, не записанный в цилиндре cyl, - в stale_.
void MediaDisk::flush_queue(int cyl) {
    for (uint32_t t = q_tail_.load(std::memory_order_relaxed); t != q_head_.load(std::memory_order_acquire);) {
        const Pending& p   = b_->queue[t % kQueue];
        const Run* const r = run_of(p.v);
        if (r == nullptr || !file_bytes(*r, r->skip + (p.v - r->first) * kSecBytes, const_cast<uint8_t*>(p.data), kSecBytes, true)) {
            if (p.v / (2u * kSecPerTrack) == static_cast<uint32_t>(cyl)) stale_ |= 1u << (p.v % (2u * kSecPerTrack));
            write_errors_++;
        }
        q_tail_.store(++t, std::memory_order_release);
    }
}

// Дорожки цилиндра want. Очередь пуста: всё записанное уже в файле. За
// краем образа - неразмеченные дорожки.
void MediaDisk::load_cylinder(int want) {
    if (want >= cyls_) {
        for (int side = 0; side < 2; side++) {
            track_build(b_->tracks[side], nullptr, 0, 0);
        }
        cyl_.store(want, std::memory_order_release);
        return;
    }
    uint32_t bad = 0;
    for (int side = 0; side < 2; side++) {
        for (unsigned r = 1; r <= kSecPerTrack; r++) {
            if (!read_sector(disk_sector(want, side, r), stage_sector(side, r))) bad |= 1u << (side * kSecPerTrack + r - 1u);
        }
    }
    build(want, bad);
    stale_ = bad;
    cyl_.store(want, std::memory_order_release);
}

// Записанные автоматом стороны цилиндра cyl - в сектора. Запись посреди
// разбора меняет счётчик, и сторона разбирается заново.
void MediaDisk::settle(int cyl) {
    for (int side = 0; side < 2 && cyl >= 0; side++) {
        for (uint32_t w; (w = writes_[side].load(std::memory_order_acquire)) != settled_[side];) {
            unpack_track(cyl, side);
            if (writes_[side].load(std::memory_order_acquire) == w) settled_[side] = w;
        }
    }
}

// Сектор по разметке TR-DOS цилиндра cyl и стороны side: номер 1..16 по
// 256 Б, CRC заголовка и данных верны, метка данных обычная.
bool MediaDisk::trdos_sector(const TrackId& f, int cyl, int side) {
    return f.c == cyl && f.h == side && f.n == 1 && f.r >= 1 && f.r <= kSecPerTrack && f.id_ok && f.dam != kNoDam && f.data_ok && f.mark >= 0xfa;
}

// Записанная автоматом сторона - в сектора. Дорожка по разметке TR-DOS (16
// разных секторов trdos_sector): сектора, отличные от stage или не
// записанные на носитель, - в файл через очередь, без места в файле - в
// ячейки, и все - в stage. Иначе - копия дорожки в cells.
void MediaDisk::unpack_track(int cyl, int side) {
    const int track_no = cyl * 2 + side;
    const Track& tr    = b_->tracks[side];
    bool layout        = tr.nid == kSecPerTrack;
    uint32_t seen      = 0;
    for (int k = 0; k < tr.nid && layout; k++) {
        const TrackId& f  = tr.id[k];
        layout            = trdos_sector(f, cyl, side) && (seen & (1u << f.r)) == 0;
        seen             |= 1u << f.r;
    }
    if (!layout) {
        if (cells_of_[track_no] == 0) {
            if (cells_used_ == kCellTracks) {
                write_errors_++;
                return;
            }
            cells_of_[track_no] = ++cells_used_;
        }
        std::memcpy(&b_->cells[cells_of_[track_no] - 1u], &tr, sizeof(Track));
        return;
    }
    cells_of_[track_no] = 0; // копия дорожки больше не нужна; место в запасе не возвращается
    for (unsigned k = 0; k < kSecPerTrack; k++) {
        const TrackId& f      = tr.id[k];
        const uint32_t v      = disk_sector(cyl, side, f.r);
        uint8_t* const staged = stage_sector(side, f.r);
        const uint32_t bit    = 1u << (side * kSecPerTrack + f.r - 1u);
        bool same             = (stale_ & bit) == 0;
        for (uint32_t i = 0; i < kSecBytes; i++) {
            const uint8_t b = tr.at(f.dam + 1u + i);
            same            = same && staged[i] == b;
            staged[i]       = b;
        }
        // Ячейка есть - в ячейку; места нет ни в файле, ни в ячейках -
        // ошибка; иначе - в очередь записи.
        const bool in_file = run_of(v) != nullptr;
        uint8_t* const s   = slot(v, !in_file);
        if (s != nullptr) {
            std::memcpy(s, staged, kSecBytes);
        } else if (!in_file) {
            write_errors_++;
        } else if (!same) { // одинаковый уже лежит на носителе
            enqueue_write(v, staged, bit);
        }
    }
}

// Сектор v - в очередь записи. Очередь полна - бит bit в stale_: сектор
// повторится при следующем разборе стороны.
void MediaDisk::enqueue_write(uint32_t v, const uint8_t* data, uint32_t bit) {
    const uint32_t h = q_head_.load(std::memory_order_relaxed);
    if (h - q_tail_.load(std::memory_order_acquire) == kQueue) {
        stale_ |= bit;
        write_errors_++;
        return;
    }
    Pending& p = b_->queue[h % kQueue];
    p.v        = static_cast<uint16_t>(v);
    std::memcpy(p.data, data, kSecBytes);
    q_head_.store(h + 1, std::memory_order_release);
    stale_ &= ~bit;
}

// Дорожки цилиндра из stage и ячеек; сторона, записанная не по разметке, -
// своей копией.
// bad - сектора, не прочитанные с носителя: бит side * 16 + r - 1.
void MediaDisk::build(int cyl, uint32_t bad) {
    for (int side = 0; side < 2; side++) {
        const int t = cyl * 2 + side;
        if (cells_of_[t] != 0) {
            std::memcpy(&b_->tracks[side], &b_->cells[cells_of_[t] - 1u], sizeof(Track));
            continue;
        }
        SectorSpec spec[kSecPerTrack];
        // Без развёртки: смещения в Bufs постоянны, и GCC разворачивает цикл в 1 КБ.
#pragma GCC unroll 1
        for (unsigned i = 0; i < kSecPerTrack; i++) {
            const uint8_t r   = kTrdosOrder[i];
            const uint32_t v  = disk_sector(cyl, side, r);
            const uint8_t* s  = slot(v, false);
            const uint8_t crc = (bad >> (side * kSecPerTrack + r - 1u)) & 1u ? kBadDataCrc : uint8_t{0};
            spec[i]           = SectorSpec{static_cast<uint8_t>(cyl), static_cast<uint8_t>(side), r, 1, false, s != nullptr ? s : stage_sector(side, r), crc};
        }
        track_build(b_->tracks[side], spec, kSecPerTrack, kGap3Trd);
    }
}
} // namespace devices::bdi
