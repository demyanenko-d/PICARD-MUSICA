// SPDX-License-Identifier: MIT
#pragma once

// ВГ93 Beta Disk Пентагона автоматом по фазам, без микрокода. Диск
// вращается сам: байт p дорожки начинается в момент n * kRev + p * kByte,
// поэтому моменты DRQ, концов команд и импульсов индекса считаются
// формулой от угла, а поиск сектора идёт по таблице заголовков дорожки.
// Времена фаз - замер модели кристалла по микрокоду на дорожке TR-DOS.
//
// Дисковод выбран записью в #FF всегда, независимо от HLD (как у Proteus и
// Unreal): шаги и TR00 идут и без загрузки головки, иначе RESTORE 03h после
// /MR шагал бы вслепую 255 раз. READY - диск вставлен; HLD видна только
// битом HEAD. HLT = 0 прижимает /IP (индекс горит всегда). Только MFM.
//
// Время - полупериоды CLK (0.5 мкс). Обращения Z80 и смены автомата идут
// строго по времени: write/read в момент t не раньше прошлого и не позже
// due(); step() исполняет смену в момент due().

#include <cstdint>

#include "devices/bdi/disk.h"

namespace devices::bdi {

// Дисковод Beta Disk: головка над цилиндром, в нём диск. Дорожки цилиндра
// под головкой берутся у диска; пока диск их читает, дисковод ждёт. Вращение
// и индекс считает ВГ93 формулой от времени. Код - в банках BDI.
struct Drive {
    Disk* disk      = nullptr; // nullptr - пусто
    int cyl         = 0;
    Track* tracks   = nullptr; // дорожки цилиндра (стороны 0 и 1); nullptr - не взяты
    bool waiting    = false;   // диск читает цилиндр
    uint64_t wait_t = 0;       // с какого момента

    // Дорожки под головкой сменились: взять у диска заново.
    void drop() {
        tracks  = nullptr;
        waiting = false;
    }
    // Дорожка стороны side под головкой; nullptr - диска нет или он её ещё
    // читает. *started_out - ожидание началось сейчас, в момент now.
    Track* track(int side, uint64_t now, bool* started_out);
    // Шаг головки на dir с упором на нуле и на последнем цилиндре: max_cyl
    // или дальше, если диск длиннее. true - головка сдвинулась.
    bool step(int dir, int max_cyl);
    bool write_protect() const { return disk == nullptr || disk->write_protect(); }
};

// --- Порты и разряды Beta Disk Пентагона со стороны Z80 ---

inline constexpr int kDrives = 4;

// Порты: регистры ВГ93 (номер регистра - A6:A5) и системный регистр.
inline constexpr uint8_t kPortCmd    = 0x1f; // запись - команда, чтение - статус
inline constexpr uint8_t kPortTrack  = 0x3f;
inline constexpr uint8_t kPortSector = 0x5f;
inline constexpr uint8_t kPortData   = 0x7f;
inline constexpr uint8_t kPortSystem = 0xff;

// Регистры автомата: ВГ93 (номер - A6:A5 порта) и системный #FF.
enum : unsigned { kRegStatus, kRegTrack, kRegSector, kRegData, kRegSys, kRegCount };

// Системный регистр, запись.
inline constexpr uint8_t kSysDriveMask = 0x03u;
inline constexpr uint8_t kSysResetNBit = 0x04u; // /MR: 0 - сброс
inline constexpr uint8_t kSysHltBit    = 0x08u;
inline constexpr uint8_t kSysSideBit   = 0x10u; // 0 - сторона 1
inline constexpr uint8_t kSysDdenNBit  = 0x40u; // /DDEN: 0 - MFM
// Системный регистр, чтение: остальные разряды - 1.
inline constexpr uint8_t kSysIntrqBit = 0x80u;
inline constexpr uint8_t kSysDrqBit   = 0x40u;
inline constexpr uint8_t kSysOnesMask = 0x3fu;

// Регистр статуса, команды типа II и III.
inline constexpr uint8_t kStBusyBit     = 0x01u;
inline constexpr uint8_t kStDrqBit      = 0x02u;
inline constexpr uint8_t kStLostBit     = 0x04u;
inline constexpr uint8_t kStCrcBit      = 0x08u;
inline constexpr uint8_t kStRnfBit      = 0x10u;
inline constexpr uint8_t kStWrtFaultBit = 0x20u; // у чтения - удалённые данные
inline constexpr uint8_t kStWprotBit    = 0x40u;
inline constexpr uint8_t kStNotReadyBit = 0x80u;
// Тип I.
inline constexpr uint8_t kStIndexBit   = 0x02u;
inline constexpr uint8_t kStTr00Bit    = 0x04u;
inline constexpr uint8_t kStSeekErrBit = 0x10u;
inline constexpr uint8_t kStHeadBit    = 0x20u;

// Команды: тип по старшим разрядам, младшие - модификаторы, у каждого типа свои.
inline constexpr uint8_t kCmdSeek       = 0x10u; // ниже - Restore
inline constexpr uint8_t kCmdStep       = 0x20u; // ниже - Restore и Seek
inline constexpr uint8_t kCmdStepIn     = 0x40u;
inline constexpr uint8_t kCmdStepOut    = 0x60u;
inline constexpr uint8_t kCmdType2      = 0x80u; // ниже - тип I
inline constexpr uint8_t kCmdWrite      = 0xa0u;
inline constexpr uint8_t kCmdReadAddr   = 0xc0u;
inline constexpr uint8_t kCmdForceInt   = 0xd0u;
inline constexpr uint8_t kCmdReadTrack  = 0xe0u;
inline constexpr uint8_t kCmdWriteTrack = 0xf0u;
inline constexpr uint8_t kCmdTypeMask   = 0xf0u;
inline constexpr uint8_t kCmdPairMask   = 0xe0u; // Step*, Read/Write Sector - пара кодов
inline constexpr uint8_t kCmdRestore    = 0x03u; // Restore со скоростью 3: после /MR
// Тип I.
inline constexpr uint8_t kCmdRateMask  = 0x03u; // скорость шагов
inline constexpr uint8_t kCmdVerify    = 0x04u; // проверка дорожки
inline constexpr uint8_t kCmdHeadLoad  = 0x08u;
inline constexpr uint8_t kCmdUpdateTrk = 0x10u; // Step: менять TRK
// Типы II и III.
inline constexpr uint8_t kCmdDeletedMark = 0x01u; // запись: метка F8
inline constexpr uint8_t kCmdSideCmp     = 0x02u; // сравнивать сторону
inline constexpr uint8_t kCmdSettle      = 0x04u; // задержка 15 мс
inline constexpr uint8_t kCmdSideSel     = 0x08u; // сторона для сравнения
inline constexpr uint8_t kCmdMulti       = 0x10u; // несколько секторов
// Force Interrupt.
inline constexpr uint8_t kForceOnIndex = 0x04u; // INTRQ на каждом индексе
inline constexpr uint8_t kForceNow     = 0x08u; // INTRQ сразу и до другой команды

inline bool is_force(uint8_t c) {
    return (c & kCmdTypeMask) == kCmdForceInt;
}

// --- Автомат ---

// Время автомата - полупериоды CLK, два на микросекунду.
inline constexpr uint32_t kHalfPerUs = 2;
constexpr uint64_t us(uint64_t n) {
    return n * kHalfPerUs;
}
constexpr uint64_t ms(uint64_t n) {
    return us(n * 1000u);
}

inline constexpr uint64_t kByte  = us(32); // байт MFM
inline constexpr uint64_t kRev   = kTrackLen * kByte;
inline constexpr uint64_t kNever = ~uint64_t{0};

class Vg93 {
public:
    // Сброс машины: #FF = 0, контроллер в сбросе до записи разряда 2.
    void reset(uint64_t t);

    // reg - kRegStatus..kRegSys (запись в kRegStatus - команда).
    void write(unsigned reg, uint8_t v, uint64_t t);
    // Чтение, снявшее флаг: статус снимает INTRQ, данные - DRQ.
    void read(unsigned reg, uint64_t t);
    uint64_t due() const;
    void step();

    // Видимое в момент t (импульс индекса в статусе типа I - от угла).
    uint8_t status(uint64_t t) const;
    uint8_t reg(unsigned r) const { return r == kRegTrack ? trk_ : r == kRegSector ? sec_ : dat_; }
    uint8_t sys() const { return static_cast<uint8_t>((intrq_ ? kSysIntrqBit : 0) | (drq_ ? kSysDrqBit : 0) | kSysOnesMask); }

    void insert(int drive, Disk* src, uint64_t t);
    void source_ready(int drive, uint64_t t);
    void swap(uint64_t t); // образы A и B местами

    // Журнал: концы команд II/III и их ошибки, ожидания цилиндра (полупериоды).
    struct Stats {
        uint32_t ends, lost, crc, rnf, waits, wait_max;
    };
    const Stats& stats() const { return st_; }
    uint8_t command() const { return cmd_; }
    int cylinder() const { return drv().cyl; }
    bool hld() const { return hld_; }

private:
    enum class Ph : uint8_t { Idle, Start, Cmp, Pulse, Search, Read, Next, WrFirst, WrCheck, Write, FmtCheck, Format, Force, End };
    // Обмен с дорожкой - фазы подряд от Read до Format: insert() проверяет диапазоном.
    static_assert(static_cast<int>(Ph::Format) - static_cast<int>(Ph::Read) == 6, "Vg93: exchange phases Read..Format are contiguous");

    Drive& drv() { return drv_[cur_]; } // выбранный дисковод
    const Drive& drv() const { return drv_[cur_]; }
    bool selected() const { return !in_reset_; }
    bool ready() const { return selected() && drv().disk != nullptr; }
    bool spins() const { return (sys_ & kSysHltBit) != 0 && ready(); }
    int side() const { return (sys_ & kSysSideBit) != 0 ? 0 : 1; }
    Track* track();
    void start(uint64_t t);
    void search(uint64_t s);
    // Поиск ждёт дорожку от источника: будильника нет, его даст source_ready.
    bool waiting_track() const { return ph_ == Ph::Search && due_ == kNever; }
    void wait_track() { due_ = kNever; }
    // Продолжить ожидавший поиск в момент t: не раньше его начала.
    void resume_search(uint64_t t) { search(search_at_ > t ? search_at_ : t); }
    void finish(uint64_t t, uint8_t flags);
    void end(uint64_t t);

    Drive drv_[kDrives] = {};
    int cur_            = 0;
    uint8_t sys_        = 0;
    bool in_reset_      = true; // /MR: разряд 2 #FF ещё не записан

    uint8_t cmd_ = kCmdRestore, trk_ = 0, sec_ = 1, dat_ = 0;
    uint8_t flags_     = 0; // разряды статуса 2..6
    uint8_t end_flags_ = 0; // флаги конца команды
    bool type1_ = true, busy_ = false, intrq_ = false, drq_ = false, hld_ = false;
    bool stepped_       = false; // тип I: шаг сделан (Step - конец на сравнении)
    bool last_cmp_      = false; // тип I: TR00 на шаге наружу - следующее сравнение последнее
    bool int_index_     = false; // D4: INTRQ на каждом индексе
    bool int_now_       = false; // D8: INTRQ держится до записи другой команды
    int dir_            = 1;
    Ph ph_              = Ph::Idle;
    uint64_t now_       = 0;
    uint64_t due_       = kNever;
    uint64_t search_at_ = 0; // начало поиска
    uint64_t base_      = 0; // начало поля: первый A1 заголовка или индекс
    uint32_t pos_       = 0; // первый байт обмена с Z80 на дорожке
    uint32_t byte_      = 0; // байт обмена от pos_ (Write Track - от индекса)
    uint32_t len_       = 0; // байтов в обмене
    uint16_t crc_       = 0;
    TrackId* id_        = nullptr; // заголовок сектора: запись данных ставит в нём DAM
    uint64_t unload_    = kNever;  // снятие HLD в простое
    uint64_t wr_t_      = kNever;  // прошлая запись в регистр: защёлка DAL
    unsigned wr_reg_    = 0;
    Stats st_           = {};
};

} // namespace devices::bdi
