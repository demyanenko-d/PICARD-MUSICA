// SPDX-License-Identifier: MIT
#include "devices/bdi/vg93.h"

namespace devices::bdi {

namespace {

// Времена фаз.
constexpr uint64_t kBusyAt    = us(16);  // BUSY и сброс флагов после записи команды
constexpr uint64_t kCmpSeek   = us(96);  // тип I: первое сравнение TRK с целью
constexpr uint64_t kCmpRest   = us(132); // у Restore - после FF в TRK
constexpr uint64_t kTr00Done  = us(304); // TR00 при шаге наружу: конец команды
constexpr uint64_t kLeadIn    = us(282); // импульс - на тике не раньше этого после сравнения
constexpr uint64_t kLeadOut   = us(318); // наружу (проверка TR00)
constexpr uint64_t kLeadStep  = us(44);  // у Step без сравнения импульс раньше на столько
constexpr uint64_t kStepGrid  = ms(1);   // тик делителя шагов
constexpr uint64_t kGridPhase = us(28);  // тики - на 28 мкс каждой миллисекунды
constexpr uint64_t kCmpBefore = us(936); // сравнение - за столько до тика следующего шага
constexpr uint64_t kRate[4]   = {ms(3), ms(6), ms(10), ms(15)};
constexpr uint64_t kSettle    = ms(15); // успокоение головки и флаг E
constexpr uint64_t kSearchAt  = us(19); // тип II/III: начало поиска
constexpr uint64_t kNotReady  = us(31); // тип II/III без READY или с защитой записи: конец
constexpr uint64_t kDrqLag    = us(10); // DRQ после конца байта
constexpr uint64_t kReadEnd   = us(30); // INTRQ после CRC
constexpr uint64_t kAddrEnd   = us(26); // Read Address: после CRC заголовка
constexpr uint64_t kVerifyEnd = us(54); // проверка дорожки: после CRC заголовка
constexpr uint64_t kRnfLag    = us(26); // RNF - после шестого индекса
constexpr uint64_t kWrCheck   = us(18); // запись: первый байт обязан быть через 8 байтов после DRQ
constexpr uint64_t kWrLost    = us(22);
constexpr uint64_t kTrackEnd  = us(14);  // Read/Write Track: конец после индекса
constexpr uint64_t kFmtDrq    = us(104); // Write Track: первый DRQ
constexpr uint64_t kForceAt   = us(14);
constexpr uint64_t kIdxLen    = 125 * kByte; // импульс индекса 4 мс
constexpr uint64_t kIdxSeen   = us(2);       // статус видит индекс с конца микрослова
constexpr uint64_t kUnloadLag = us(12);      // HLD снимается после 15-го индекса простоя
constexpr int kIdxTimeout     = 6;           // поиск - до шестого индекса
constexpr int kMaxCyl         = 83;          // упор головки: цилиндр 83 (диск длиннее - его последний)

// Write Track: особые байты от Z80.
constexpr uint8_t kFmtA1  = 0xf5u; // A1 с меткой, начало CRC
constexpr uint8_t kFmtC2  = 0xf6u; // C2 с меткой
constexpr uint8_t kFmtCrc = 0xf7u; // два байта CRC

// Ближайший момент не раньше t, когда начинается байт p оборота.
uint64_t at(uint64_t t, uint32_t p) {
    const uint64_t x = t - t % kRev + p * kByte;
    return x >= t ? x : x + kRev;
}

// Сколько полупериодов в момент t прошло от начала импульса индекса, видимого
// статусом (kIdxSeen после начала оборота).
uint64_t index_phase(uint64_t t) {
    return (t + kRev - kIdxSeen) % kRev;
}
// Ближайший после t край импульса: конец идущего или начало следующего.
uint64_t index_edge(uint64_t t) {
    const uint64_t r = index_phase(t);
    return t - r + (r < kIdxLen ? kIdxLen : kRev);
}

uint32_t dist(uint32_t from, uint32_t to) {
    return (to + kTrackLen - from) % kTrackLen;
}

// Команды по старшим разрядам.
bool is_seek(uint8_t c) { // Restore, Seek
    return c < kCmdStep;
}
bool is_write(uint8_t c) {
    return (c & kCmdPairMask) == kCmdWrite;
}
bool is_addr(uint8_t c) {
    return (c & kCmdTypeMask) == kCmdReadAddr;
}
bool is_rtrack(uint8_t c) {
    return (c & kCmdTypeMask) == kCmdReadTrack;
}
bool is_wtrack(uint8_t c) {
    return (c & kCmdTypeMask) == kCmdWriteTrack;
}

// Байт p дорожки с переносом через индекс.
void put(Track& tr, uint32_t p, uint8_t v, bool mark = false) {
    tr.put(p % kTrackLen, v, mark);
}

} // namespace

void Vg93::reset(uint64_t t) {
    sys_ = 0xff;
    write(kRegSys, 0, t);
}

Track* Vg93::track() {
    if (!ready()) return nullptr;
    bool started   = false;
    Track* const t = drv().track(side(), now_, &started);
    if (started) st_.waits++;
    return t;
}

void Vg93::write(unsigned reg, uint8_t v, uint64_t t) {
    now_ = t;
    if (reg == kRegSys) {
        const uint8_t old = sys_;
        sys_              = v;
        if (((v ^ old) & kSysDriveMask) != 0) {
            cur_ = v & kSysDriveMask;
            drv().drop();
        }
        const bool mr = (v & kSysResetNBit) == 0;
        if (mr && !in_reset_) {
            // /MR: всё стоит, SEC = 1, после снятия - RESTORE 03h.
            in_reset_ = true;
            busy_     = false;
            drq_      = false;
            intrq_    = false;
            hld_      = false;
            sec_      = 1;
            ph_       = Ph::Idle;
            unload_   = kNever;
        } else if (!mr && in_reset_) {
            in_reset_ = false;
            cmd_      = kCmdRestore;
            ph_       = Ph::Start;
            due_      = t + kBusyAt;
        }
        return;
    }
    if (in_reset_) return;
    // Защёлка шины у кристалла одна: записи в одно микрослово отдают
    // прежнему регистру байт второй.
    if (t / 8 == wr_t_ / 8 && reg != wr_reg_) {
        if (wr_reg_ == kRegTrack) trk_ = v;
        if (wr_reg_ == kRegSector) sec_ = v;
        if (wr_reg_ == kRegData) dat_ = v;
    }
    wr_t_   = t;
    wr_reg_ = reg;
    switch (reg) {
        case kRegStatus:
            intrq_   = false;
            int_now_ = false;
            if (is_force(v)) {
                cmd_       = busy_ ? cmd_ : v;
                int_index_ = (v & kForceOnIndex) != 0;
                int_now_   = (v & kForceNow) != 0;
                ph_        = Ph::Force;
                due_       = t + kForceAt;
            } else if (!busy_ && ph_ != Ph::Start) {
                cmd_       = v;
                int_index_ = false;
                ph_        = Ph::Start;
                due_       = t + kBusyAt;
            }
            break;
        case kRegTrack:
            trk_ = v;
            break;
        case kRegSector:
            sec_ = v;
            break;
        default:
            dat_ = v;
            drq_ = false;
    }
}

void Vg93::read(unsigned reg, uint64_t t) {
    now_ = t;
    if (reg == kRegStatus && !int_now_) intrq_ = false;
    if (reg == kRegData) drq_ = false;
}

uint8_t Vg93::status(uint64_t t) const {
    uint8_t s = static_cast<uint8_t>(flags_ | (busy_ ? kStBusyBit : 0) | (!ready() ? kStNotReadyBit : 0));
    if (!type1_) return static_cast<uint8_t>(s | (drq_ ? kStDrqBit : 0));
    const Drive& d = drv();
    if (ready() && d.write_protect()) s |= kStWprotBit;
    if (hld_ && selected() && (sys_ & kSysHltBit) != 0) s |= kStHeadBit;
    if (selected() && d.cyl == 0) s |= kStTr00Bit;
    if ((sys_ & kSysHltBit) == 0 || (spins() && index_phase(t) < kIdxLen)) s |= kStIndexBit;
    return s;
}

uint64_t Vg93::due() const {
    uint64_t d = ph_ == Ph::Idle ? unload_ : due_;
    // Края импульса индекса: в статусе типа I и для D4.
    if ((type1_ || int_index_) && spins()) {
        const uint64_t e = index_edge(now_);
        if (e < d) d = e;
    }
    return d;
}

void Vg93::step() {
    const uint64_t t     = due();
    const uint64_t phase = ph_ == Ph::Idle ? unload_ : due_;
    now_                 = t;
    if (t != phase) {
        if (int_index_ && t % kRev == kIdxSeen) intrq_ = true;
        return;
    }
    const uint8_t c = cmd_;
    Track* tr       = nullptr;
    switch (ph_) {
        case Ph::Idle: // простой 15 оборотов: головка поднимается
            hld_         = false;
            unload_      = kNever;
            drv().tracks = nullptr;
            return;
        case Ph::Start:
            start(t);
            return;
        case Ph::Force:
            // Прерывание: идущая команда стоит, флаги как были; без
            // команды статус - типа I.
            if (!busy_) {
                type1_ = true;
                flags_ = 0;
            }
            busy_  = false;
            intrq_ = int_now_;
            ph_    = Ph::Idle;
            return;
        case Ph::Cmp: {
            bool done = is_seek(c) ? trk_ == dat_ : stepped_;
            if (is_seek(c) && !done) dir_ = dat_ > trk_ ? 1 : -1;
            if (!done && dir_ < 0 && selected() && drv().cyl == 0) {
                trk_      = 0;
                due_      = t + kTr00Done;
                ph_       = Ph::Cmp;
                last_cmp_ = true;
                return;
            }
            if (last_cmp_) done = true;
            if (!done) {
                const uint64_t x = t + (dir_ > 0 ? kLeadIn : kLeadOut) - (is_seek(c) ? 0 : kLeadStep) - kGridPhase;
                due_             = x + (kStepGrid - x % kStepGrid) % kStepGrid + kGridPhase;
                ph_              = Ph::Pulse;
            } else if ((c & kCmdVerify) != 0) {
                hld_ = true;
                search(t + kSettle);
            } else {
                finish(t, 0);
            }
            return;
        }
        case Ph::Pulse:
            if (is_seek(c) || (c & kCmdUpdateTrk) != 0) trk_ = static_cast<uint8_t>(trk_ + dir_);
            if (selected() && drv().step(dir_, kMaxCyl)) (void)track(); // цилиндр заказан с шагом, а не с поиском
            stepped_ = true;
            due_     = t + kRate[c & kCmdRateMask] - kCmpBefore;
            ph_      = Ph::Cmp;
            return;
        case Ph::Search:
            search(search_at_);
            return;
        case Ph::Read: {
            tr = track();
            if (drq_) flags_ |= kStLostBit;
            dat_ = tr != nullptr ? tr->at(pos_ + byte_) : 0;
            if (byte_ == 0 && is_addr(c)) sec_ = dat_;
            drq_ = true;
            if (++byte_ < len_) {
                due_ += kByte;
                return;
            }
            const uint64_t crc_end = t - kDrqLag + (is_addr(c) || is_rtrack(c) ? 0 : 2 * kByte);
            if (is_rtrack(c)) {
                finish(base_ + kRev + kTrackEnd, 0);
            } else if (is_addr(c)) {
                finish(crc_end + kAddrEnd, id_->id_ok ? 0 : kStCrcBit);
            } else if (!id_->data_ok) {
                finish(crc_end + kReadEnd, kStCrcBit);
            } else if ((c & kCmdMulti) != 0) {
                due_ = crc_end;
                ph_  = Ph::Next;
            } else {
                finish(crc_end + kReadEnd, 0);
            }
            return;
        }
        case Ph::Next: // несколько секторов: следующий
            sec_++;
            search(t);
            return;
        case Ph::WrFirst: // DRQ первого байта; Write Track проверяет его через три байта
            drq_ = true;
            due_ = is_wtrack(c) ? t + 3 * kByte : base_ + 20 * kByte + kWrCheck;
            ph_  = is_wtrack(c) ? Ph::FmtCheck : Ph::WrCheck;
            return;
        case Ph::WrCheck: {
            tr = track();
            if (drq_ || tr == nullptr) {
                flags_ |= kStLostBit;
                finish(t - kWrCheck + kWrLost, 0);
                return;
            }
            // 12 нулей, три A1 и метка - перед данными.
            for (uint32_t i = 0; i < kSyncLen; i++) {
                put(*tr, pos_ + kTrackLen - (kSyncLen + 4) + i, 0);
            }
            for (uint32_t i = 0; i < 3; i++) {
                put(*tr, pos_ + kTrackLen - 4 + i, kMfmA1, true);
            }
            const uint8_t mark = (c & kCmdDeletedMark) != 0 ? kMfmDeletedMark : kMfmDataMark;
            put(*tr, pos_ + kTrackLen - 1, mark);
            crc_  = crc16(crc16(kCrcInit, kA1x3, 3), &mark, 1);
            byte_ = 1;
            due_  = base_ + kDataAt * kByte + kDrqLag;
            ph_   = Ph::Write;
            return;
        }
        case Ph::Write: {
            tr        = track();
            uint8_t v = dat_;
            if (byte_ > 1 && drq_) {
                flags_ |= kStLostBit;
                v       = 0;
            }
            if (tr != nullptr) put(*tr, pos_ + byte_ - 1, v);
            crc_ = crc16(crc_, &v, 1);
            if (byte_ < len_) {
                drq_ = true;
                byte_++;
                due_ += kByte;
                return;
            }
            if (tr != nullptr) {
                put(*tr, pos_ + len_, static_cast<uint8_t>(crc_ >> 8));
                put(*tr, pos_ + len_ + 1, static_cast<uint8_t>(crc_));
                put(*tr, pos_ + len_ + 2, 0xff);
                TrackId& id = *id_;
                id.dam      = static_cast<uint16_t>((pos_ + kTrackLen - 1) % kTrackLen);
                id.mark     = (c & kCmdDeletedMark) != 0 ? kMfmDeletedMark : kMfmDataMark;
                id.data_ok  = true;
                drv().disk->written(drv().cyl, side());
            }
            if ((c & kCmdMulti) != 0) { // несколько секторов: следующий, как у чтения
                due_ = t - kDrqLag + 4 * kByte;
                ph_  = Ph::Next;
                return;
            }
            finish(t - kDrqLag + 4 * kByte + kReadEnd, 0);
            return;
        }
        case Ph::FmtCheck:
            if (drq_) {
                flags_ |= kStLostBit;
                finish(t + kDrqLag, 0);
                return;
            }
            search(t);
            return;
        case Ph::Format: {
            // Байт k дорожки от индекса: F5 - A1-метка и начало CRC, F6 -
            // C2-метка, F7 - два байта CRC.
            tr        = track();
            uint8_t v = dat_;
            if (byte_ > 0 && drq_) {
                flags_ |= kStLostBit;
                v       = 0;
            }
            if (tr != nullptr) {
                if (v == kFmtA1) {
                    if (byte_ == 0 || !tr->mark(byte_ - 1) || tr->data[byte_ - 1] != kMfmA1) crc_ = kCrcInit;
                    put(*tr, byte_, kMfmA1, true);
                    crc_ = crc16(crc_, kA1x3, 1);
                } else if (v == kFmtC2) {
                    put(*tr, byte_, kMfmC2, true);
                } else if (v == kFmtCrc) {
                    put(*tr, byte_, static_cast<uint8_t>(crc_ >> 8));
                    if (byte_ + 1 < kTrackLen) put(*tr, ++byte_, static_cast<uint8_t>(crc_));
                } else {
                    put(*tr, byte_, v);
                    crc_ = crc16(crc_, &v, 1);
                }
            }
            drq_ = true;
            if (++byte_ < kTrackLen) {
                due_ = base_ + byte_ * kByte + kDrqLag;
                return;
            }
            if (tr != nullptr) {
                track_index(*tr);
                drv().disk->written(drv().cyl, side());
            }
            finish(base_ + kRev + kTrackEnd, 0);
            return;
        }
        case Ph::End:
            end(t);
            return;
    }
}

void Vg93::start(uint64_t t) {
    const uint8_t c   = cmd_;
    const uint64_t t0 = t - kBusyAt;
    busy_             = true;
    drq_              = false;
    flags_            = 0;
    type1_            = c < kCmdType2;
    unload_           = kNever;
    if (type1_) {
        if ((c & kCmdHeadLoad) != 0) {
            hld_ = true;
        } else if ((c & kCmdVerify) == 0) {
            hld_ = false;
        }
        if (c < kCmdSeek) {
            trk_ = 0xff;
            dat_ = 0;
        }
        if ((c & kCmdPairMask) == kCmdStepIn) dir_ = 1;
        if ((c & kCmdPairMask) == kCmdStepOut) dir_ = -1;
        stepped_  = false;
        last_cmp_ = false;
        due_      = t0 + (c < kCmdSeek ? kCmpRest : kCmpSeek);
        ph_       = Ph::Cmp;
        return;
    }
    const bool wr = is_write(c) || is_wtrack(c);
    if (!ready()) {
        finish(t0 + kNotReady, 0);
        return;
    }
    hld_ = true; // типы II и III загружают головку сами
    if (wr && drv().write_protect()) {
        finish(t0 + kNotReady, kStWprotBit);
        return;
    }
    const uint64_t s = t0 + kSearchAt + ((c & kCmdSettle) != 0 ? kSettle : 0);
    if (is_wtrack(c)) {
        due_ = t0 + kFmtDrq;
        ph_  = Ph::WrFirst;
        return;
    }
    search(s);
}

// Поиск от момента s: ближайший подходящий заголовок, у дорожек - индекс;
// до шестого индекса, иначе RNF (у проверки типа I - Seek Error). Дорожки
// ещё нет - ждать источника.
void Vg93::search(uint64_t s) {
    search_at_ = s;
    ph_        = Ph::Search;
    if (s > now_) {
        due_ = s;
        return;
    }
    Track* tr = track();
    if (tr == nullptr) {
        wait_track();
        return;
    }
    const uint8_t c    = cmd_;
    const uint64_t tmo = spins() ? at(s, 0) + (kIdxTimeout - 1) * kRev : kNever;
    if (is_rtrack(c) || is_wtrack(c)) {
        base_ = at(s, 0);
        if (!spins()) base_ = kNever;
        byte_ = 0;
        len_  = kTrackLen - 1; // байт под индексом DRQ уже не даёт
        pos_  = 0;
        due_  = base_ == kNever ? kNever : base_ + (is_rtrack(c) ? kByte : 0) + kDrqLag;
        ph_   = is_rtrack(c) ? Ph::Read : Ph::Format;
        crc_  = kCrcInit;
        return;
    }
    uint64_t best = kNever, bad = kNever;
    TrackId* id = nullptr;
    for (int i = 0; i < tr->nid; i++) {
        TrackId& d = tr->id[i];
        bool match = is_addr(c) || d.c == trk_;
        if (!type1_ && !is_addr(c)) match = match && d.r == sec_ && ((c & kCmdSideCmp) == 0 || (d.h != 0) == ((c & kCmdSideSel) != 0));
        if (!match) continue;
        const uint64_t f = at(s + 4 * kByte, d.a1);
        if (!d.id_ok && !is_addr(c)) {
            if (f < bad) bad = f;
        } else if (f < best) {
            best = f;
            id   = &d;
        }
    }
    if (id == nullptr || best >= tmo) {
        if (bad < tmo) flags_ |= kStCrcBit;
        if (tmo == kNever) {
            wait_track();
            return;
        }
        finish(tmo + kRnfLag, type1_ ? kStSeekErrBit : kStRnfBit);
        return;
    }
    if (bad < best) flags_ |= kStCrcBit;
    id_   = id;
    base_ = best;
    byte_ = 0;
    if (type1_) {
        flags_ &= static_cast<uint8_t>(~kStCrcBit);
        finish(best + kIdLen * kByte + kVerifyEnd, 0);
    } else if (is_addr(c)) {
        pos_ = id->a1 + 4u;
        len_ = 6;
        due_ = best + 5 * kByte + kDrqLag;
        ph_  = Ph::Read;
    } else if (is_write(c) && !drv().disk->stores(drv().cyl, side(), id->r)) {
        // За концом короткого образа: писать некуда - ошибка записи, а не
        // потеря молча (файл образа не дописывается).
        finish(best + 12 * kByte, kStWrtFaultBit);
    } else if (is_write(c)) {
        pos_ = (id->a1 + kDataAt) % kTrackLen;
        len_ = sector_len(id->n);
        due_ = best + 12 * kByte + kDrqLag;
        ph_  = Ph::WrFirst;
    } else if (id->dam == kNoDam) {
        finish(best + 58 * kByte, kStRnfBit);
    } else {
        pos_ = (id->dam + 1u) % kTrackLen;
        len_ = sector_len(id->n);
        if ((id->mark & kMfmDeletedMask) == kMfmDeletedMark) flags_ |= kStWrtFaultBit;
        due_ = best + (dist(id->a1, pos_) + 1) * kByte + kDrqLag;
        ph_  = Ph::Read;
    }
}

// INTRQ микрокод ставит на конце слова: t % 8 == 7.
void Vg93::finish(uint64_t t, uint8_t flags) {
    end_flags_ = flags;
    due_       = t | 7;
    ph_        = Ph::End;
}

void Vg93::end(uint64_t t) {
    flags_ |= end_flags_;
    busy_   = false;
    intrq_  = true;
    ph_     = Ph::Idle;
    if (!type1_) {
        st_.ends++;
        if ((flags_ & kStLostBit) != 0) st_.lost++;
        if ((flags_ & kStCrcBit) != 0) st_.crc++;
        if ((flags_ & kStRnfBit) != 0) st_.rnf++;
    }
    // 15 индексов простоя - головка поднимается.
    unload_ = spins() ? at(t + 1, 0) + 14 * kRev + kUnloadLag : kNever;
}

// Смена диска выбранного дисковода посреди команды: позиция в дорожке и
// заголовок - от прежнего диска. Чтение и запись кончаются ошибкой (TR-DOS
// повторит на новом), иначе остаток сектора ушёл бы в чужой образ. Поиск,
// ждавший цилиндра, ищет заново: drop() снял ожидание, и будильника от
// источника больше не будет.
void Vg93::insert(int drive, Disk* src, uint64_t t) {
    now_               = t;
    const bool changed = drv_[drive].disk != src;
    drv_[drive].disk   = src;
    if (drive != cur_) return;
    drv().drop();
    if (waiting_track()) {
        resume_search(t);
    } else if (changed && ph_ >= Ph::Read && ph_ <= Ph::Format && ph_ != Ph::Next) {
        finish(t, kStRnfBit);
    }
}

void Vg93::source_ready(int drive, uint64_t t) {
    now_     = t;
    Drive& d = drv();
    if (drive != cur_ || d.tracks != nullptr || !d.waiting) return;
    (void)track();
    if (d.tracks == nullptr) return;
    d.waiting        = false;
    const uint64_t w = t - d.wait_t;
    if (w > st_.wait_max) st_.wait_max = static_cast<uint32_t>(w);
    if (waiting_track()) resume_search(t);
}

void Vg93::swap(uint64_t t) {
    // Через insert обоим: смену видит тот, кто сравнивает прежний диск с новым.
    Disk* const a = drv_[0].disk;
    Disk* const b = drv_[1].disk;
    insert(0, b, t);
    insert(1, a, t);
}

Track* Drive::track(int side, uint64_t now, bool* started_out) {
    *started_out = false;
    if (disk == nullptr) return nullptr;
    if (tracks == nullptr) {
        tracks = disk->cylinder(cyl);
        if (tracks == nullptr && !waiting) {
            waiting      = true;
            wait_t       = now;
            *started_out = true;
        }
    }
    return tracks != nullptr ? &tracks[side] : nullptr;
}

bool Drive::step(int dir, int max_cyl) {
    const int c   = cyl + dir;
    const int top = disk != nullptr && disk->cylinders() > max_cyl ? disk->cylinders() - 1 : max_cyl;
    if (c < 0 || c > top || c == cyl) return false;
    cyl = c;
    drop();
    return true;
}

} // namespace devices::bdi
