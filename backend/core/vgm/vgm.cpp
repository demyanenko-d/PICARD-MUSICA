// SPDX-License-Identifier: MIT
#include "core/vgm/vgm.h"

#include <cassert>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/vgm/vgm_kinds.h"

namespace soundsinth::vgm {

namespace {

// Команда чипу: a, b, d - её байты после кода, недостающие - ноль.
void unit_write(Unit& u, uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d = 0) {
    if (!addressed(u.spec, cmd, a, b)) return;
    visit(u, [&](auto* c) { c->write(at, cmd, a, b, d); });
}

// Кусок шага: подача держит лишь несколько кадров, рендер - kPieceFrames.
constexpr uint32_t kPieceFrames = 8u * kBatch;
constexpr uint32_t piece(uint32_t left) {
    return left < kPieceFrames ? left : kPieceFrames;
}

} // namespace

uint32_t command_bytes(const uint8_t* p, uint32_t left, uint32_t version) {
    const uint8_t cmd = p[0];
    uint32_t len      = 0;
    if (cmd < 0x30) {
        len = 1;
    } else if (cmd <= 0x3f) {
        len = 2;
    } else if (cmd >= 0x40 && cmd <= 0x4e) {
        len = version >= 0x160 ? 3 : 2;
    } else if (cmd == 0x4f || cmd == 0x50) {
        len = 2;
    } else if (cmd >= 0x51 && cmd <= 0x5f) {
        len = 3;
    } else if (cmd == fmt::kCmdWait) {
        len = 3;
    } else if (cmd == fmt::kCmdWait60 || cmd == fmt::kCmdWait50 || (cmd >= fmt::kCmdWaitShort && cmd <= fmt::kCmdOpn2DacLast)) {
        len = 1;
    } else if (cmd == 0x64) {
        len = 4;
    } else if (cmd == fmt::kCmdDataBlock) {
        len = left >= fmt::kDataBlockHeadBytes ? fmt::kDataBlockHeadBytes + (le32(p + 3) & fmt::kDataBlockSizeMask) : 0;
    } else if (cmd == fmt::kCmdRamCopy) {
        len = 12;
    } else if (cmd == 0x90 || cmd == 0x91 || cmd == 0x95) {
        len = 5;
    } else if (cmd == 0x92) {
        len = 6;
    } else if (cmd == 0x93) {
        len = 11;
    } else if (cmd == 0x94) {
        len = 2;
    } else if (cmd >= 0xa0 && cmd <= 0xbf) {
        len = 3;
    } else if (cmd >= 0xc0 && cmd <= 0xdf) {
        len = 4;
    } else if (cmd >= 0xe0) {
        len = 5;
    }
    return len <= left ? len : 0;
}

bool addressed(const ChipSpec& s, uint8_t cmd, uint8_t a, uint8_t b) {
    if (cmd != s.cmd && cmd != s.alt) return false;
    if (s.route == kRouteNone) return true;
    return (((s.route == kRouteA ? a : b) & 0x80u) != 0) == s.second;
}

// Куски - пока впереди меньше n отсчётов. Места под кусок мало - непрочитанное
// уходит к началу данных: позиция журнала только у курсора.
void Player::fill(uint32_t n) {
    constexpr uint32_t kRoom = 12u * 1024u; // кусок кадра с бипером - до ~10 КБ
    while (feed_.more != nullptr && ahead_ < n) {
        if (feed_cap_ - size_ < kRoom) {
            const uint32_t keep = size_ - cursor_.pos;
            std::memmove(feed_buf_ + info_.data_start, feed_buf_ + cursor_.pos, keep);
            size_       = info_.data_start + keep;
            cursor_.pos = info_.data_start;
        }
        uint32_t samples = 0;
        const uint32_t b = feed_.more(feed_.self, feed_buf_ + size_, feed_cap_ - size_, &samples);
        if (b == 0 && samples == 0) {
            feed_.more = nullptr;
            return;
        }
        size_  += b;
        ahead_ += samples;
    }
}

uint32_t Player::total_frames() const {
    if (info_.loop_start == 0) return info_.total_samples;
    return loops_ == 0 ? 0 : info_.total_samples + info_.loop_samples * (loops_ - 1u);
}

uint32_t Player::heard() const {
    uint32_t n = 0;
    for (uint32_t i = 0; i < info_.count; i++) {
        n += visit(*units_[i], [](auto* c) { return unit_heard(*c); });
    }
    return n;
}

bool Player::shown(uint32_t i) const {
    return i < info_.count && (!info_.chips[i].standby || units_[i]->live);
}

// Кусок образа памяти - в таблицу; повторный проход журнала его не дублирует,
// а делает последним: запись в память чипа на петле снова самая свежая.
void Blocks::rom_add(const RomBlock& block) {
    for (uint32_t i = 0; i < rom_count; i++) {
        if (rom[i].file_offset != block.file_offset) continue;
        if (i + 1u == rom_count) return;
        std::memmove(&rom[i], &rom[i + 1u], (rom_count - 1u - i) * sizeof(RomBlock));
        rom[rom_count - 1u] = block;
        return;
    }
    if (rom_count < kRom) rom[rom_count++] = block;
}

// Блок отсчётов ЦАП - в банк; блок, который журнал проходит повторно (петля,
// обход батча каждым чипом), уже там.
void Blocks::pcm_add(uint8_t type, uint32_t file_offset, uint32_t size) {
    for (uint32_t i = 0; i < pcm_count; i++) {
        if (pcm[i].file_offset == file_offset) return;
    }
    if (pcm_count == kPcm) return;
    pcm[pcm_count++] = Pcm{file_offset, (size & 0xffffffu) | (static_cast<uint32_t>(type) << 24)};
}

uint32_t Blocks::pcm_bytes(uint8_t type) const {
    uint32_t n = 0;
    for (uint32_t i = 0; i < pcm_count; i++) {
        if (pcm[i].type() == type) n += pcm[i].size();
    }
    return n;
}

bool Blocks::pcm_block(uint8_t type, uint32_t id, uint32_t& from, uint32_t& size) const {
    from = 0;
    for (uint32_t i = 0; i < pcm_count; i++) {
        if (pcm[i].type() != type) continue;
        if (id-- == 0) {
            size = pcm[i].size();
            return true;
        }
        from += pcm[i].size();
    }
    return false;
}

const RomBlock* Blocks::rom_find(uint8_t type, bool second, uint32_t addr, uint32_t& last) const {
    auto in = [&](const RomBlock& b) { return b.type == type && b.second == second && addr - b.start < b.size; };
    // Запись в память чипа (виды от 0xC0) перекрывается поздней по ходу
    // журнала: найденный раньше кусок годен, пока позже нет другого.
    bool stale = last >= rom_count || !in(rom[last]);
    for (uint32_t j = last + 1u; !stale && type >= 0xc0 && j < rom_count; j++) {
        stale = in(rom[j]);
    }
    if (stale) {
        uint32_t i = rom_count;
        while (i != 0 && !in(rom[i - 1u])) {
            i--;
        }
        if (i == 0) return nullptr;
        last = i - 1u;
    }
    return &rom[last];
}

const RomBlock* Blocks::rom_find(uint8_t type, bool second, uint32_t addr, RomCursor& cur) const {
    if (type >= 0xc0) return rom_find(type, second, addr, cur.at[0]);
    auto in = [&](const RomBlock& b) { return b.type == type && b.second == second && addr - b.start < b.size; };
    for (const uint32_t i : cur.at) {
        if (i < rom_count && in(rom[i])) return &rom[i];
    }
    uint32_t i = rom_count;
    while (i != 0 && !in(rom[i - 1u])) {
        i--;
    }
    if (i == 0) return nullptr;
    cur.at[cur.next] = i - 1u;
    cur.next         = (cur.next + 1u) % RomCursor::kWays;
    return &rom[i - 1u];
}

uint8_t Blocks::rom_byte(uint8_t type, bool second, uint32_t addr, RomCursor& cur) const {
    const RomBlock* b = rom_find(type, second, addr, cur);
    return b != nullptr ? data[b->file_offset + (addr - b->start)] : uint8_t{0};
}

uint32_t Blocks::rom_extent(uint8_t type, bool second) const {
    uint32_t end = 0;
    for (uint32_t i = 0; i < rom_count; i++) {
        if (rom[i].type != type || rom[i].second != second) continue;
        const uint32_t e = rom[i].total != 0 ? rom[i].total : rom[i].start + rom[i].size;
        if (e > end) end = e;
    }
    return end;
}

uint8_t Blocks::rom_byte(uint8_t type, bool second, uint32_t addr, uint32_t& last) const {
    const RomBlock* b = rom_find(type, second, addr, last);
    return b != nullptr ? data[b->file_offset + (addr - b->start)] : uint8_t{0};
}

uint8_t Blocks::pcm_byte(uint8_t type, uint32_t pos, PcmCursor& cur) const {
    if (cur.index < pcm_count && pcm[cur.index].type() == type && pos >= cur.base && pos - cur.base < pcm[cur.index].size()) {
        return data[pcm[cur.index].file_offset + (pos - cur.base)];
    }
    uint32_t base = 0;
    for (uint32_t i = 0; i < pcm_count; i++) {
        if (pcm[i].type() != type) continue;
        if (pos - base < pcm[i].size()) {
            cur = PcmCursor{i, base};
            return data[pcm[i].file_offset + (pos - base)];
        }
        base += pcm[i].size();
    }
    return 0x80;
}

// Команды журнала на n отсчётов с места c - чипу u, с номером отсчёта.
// Отсчёт ЦАП из банка (0x8n) приходит записью в регистр 0x2A первого YM2612.
// Команды чужих чипов и их блоки данных пропускаются по длине. skip -
// перемотка: все записи ложатся в отсчёт 0, времени чипам она не даёт.
void Player::scan(Cursor& c, uint32_t n, Unit& u, bool skip) {
    // Блоки данных учитывает проход первого чипа: остальные идут по тем же
    // командам батча позже, таблицы к ним уже готовы.
    const bool first         = &u == units_[0];
    uint32_t at              = 0;
    bool looped_without_wait = false; // петля пройдена без единой паузы
    while (at < n) {
        if (c.wait != 0) {
            const uint32_t step  = c.wait < n - at ? c.wait : n - at;
            c.wait              -= step;
            at                  += step;
            looped_without_wait  = false;
            continue;
        }
        if (c.ended) return;
        const uint32_t left = c.pos < limit_ ? limit_ - c.pos : 0;
        // Журнал ещё грузится, а команда за границей готового: остаток куска
        // - ожидание, курсор стоит.
        if (left == 0 && limit_ < size_) {
            stalled_ = true;
            return;
        }
        const uint8_t cmd = left != 0 ? data_[c.pos] : fmt::kCmdEnd;
        const uint8_t* p  = data_ + c.pos;
        if (cmd == fmt::kCmdEnd) {
            const bool again = info_.loop_start != 0 && !looped_without_wait && (loops_ == 0 || c.loops + 1u < loops_);
            if (!again) {
                c.ended = true;
                return;
            }
            c.loops++;
            c.pos               = info_.loop_start;
            looped_without_wait = true;
            continue;
        }
        // Неизвестная или обрезанная команда: длины нет, дальше не пройти.
        const uint32_t len = command_bytes(p, left, info_.version);
        if (len == 0 && limit_ < size_) {
            stalled_ = true;
            return;
        }
        if (len == 0) {
            c.ended  = true;
            c.broken = true;
            return;
        }
        const uint32_t to = skip ? 0u : at;
        if (cmd == fmt::kCmdWait) {
            c.wait = le16(p + 1);
        } else if (cmd == fmt::kCmdWait60) {
            c.wait = fmt::kWait60Samples;
        } else if (cmd == fmt::kCmdWait50) {
            c.wait = fmt::kWait50Samples;
        } else if (cmd >= fmt::kCmdWaitShort && cmd <= fmt::kCmdWaitShortLast) {
            c.wait = (cmd & 0x0fu) + 1u;
        } else if (cmd >= fmt::kCmdOpn2Dac && cmd <= fmt::kCmdOpn2DacLast) {
            // Байт PCM - только YM2612 этой команды (маршрута у него нет -
            // адресат по коду): PSG рядом и второй YM2612 лишь сдвигают позицию.
            if (u.spec.cmd == fmt::kCmdOpn2 || u.spec.alt == fmt::kCmdOpn2) {
                unit_write(u, to, fmt::kCmdOpn2, fmt::kOpn2DacReg, blocks_.pcm_byte(0, c.pcm, pcm_cursor_));
            }
            ++c.pcm;
            c.wait = cmd & 0x0fu;
        } else if (cmd == fmt::kCmdPcmSeek) {
            c.pcm = le32(p + 1);
        } else if (cmd == fmt::kCmdDataBlock) {
            if (first && p[2] < 0x40) blocks_.pcm_add(p[2], c.pos + fmt::kDataBlockHeadBytes, len - fmt::kDataBlockHeadBytes);
            // Образ памяти: полный размер, адрес начала куска, данные;
            // разряд 31 длины блока - образ второго чипа.
            // Запись в память чипа: адрес начала (16 разрядов у видов до 0xE0)
            // и данные.
            const bool two = (le32(p + 3) & fmt::kDataBlockSecondChip) != 0;
            // RomBlock{start, size, file_offset, total, second, type}.
            if (p[2] >= 0x80 && p[2] < 0xc0 && len >= 15u) {
                if (first) blocks_.rom_add(RomBlock{le32(p + 11), len - 15u, c.pos + 15u, le32(p + 7), two, p[2]});
            } else if (p[2] >= 0xc0 && p[2] < 0xe0 && len >= 9u) {
                if (first) blocks_.rom_add(RomBlock{le16(p + 7), len - 9u, c.pos + 9u, 0, two, p[2]});
                visit(u, [&](auto* chip) { chip->data_cmd(to, p, len); });
            } else if (first && p[2] >= 0xe0 && len >= 11u) {
                blocks_.rom_add(RomBlock{le32(p + 7), len - 11u, c.pos + 11u, 0, two, p[2]});
            }
        } else if (cmd == fmt::kCmdRamCopy) {
            visit(u, [&](auto* chip) { chip->data_cmd(to, p, len); });
        } else if (cmd >= 0x90 && cmd <= 0x95) {
            visit(u, [&](auto* chip) { chip->stream_cmd(to, p); });
        } else if (len == 2) {
            unit_write(u, to, cmd, p[1], 0);
        } else if (len == 3) {
            unit_write(u, to, cmd, p[1], p[2]);
        } else if (len == 4) {
            unit_write(u, to, cmd, p[1], p[2], p[3]);
        } else if (len == 5) {
            if (addressed(u.spec, cmd, p[1], p[2])) visit(u, [&](auto* chip) { chip->long_cmd(to, p); });
        }
        c.pos += len;
    }
}

// Батч: каждый чип проходит команды журнала на n отсчётов с места cursor_
// кусками по kBatch и сводит свой выход в mix. Куски чипа идут подряд: пока
// чип считает, его код не вытесняется из кэша XIP кодом остальных. Перемотка
// (skip) кладёт записи в отсчёт 0 и считает один отсчёт.
void Player::batch(int32_t* mix_l, int32_t* mix_r, uint32_t n, bool skip) {
    // Каждый чип проходит журнал батча от cursor_ и встаёт на той же команде:
    // курсор после батча - любой из них.
    Cursor next = cursor_;
#if !PICO_ON_DEVICE
    uint32_t end_pos = 0;
#endif
    // Граница готового - одна на батч: все чипы встают на одной команде.
    limit_   = ready_ != nullptr ? ready_->load(std::memory_order_acquire) : size_;
    stalled_ = false;
    for (uint32_t i = 0; i < info_.count; i++) {
        Unit& u = *units_[i];
        next    = cursor_;
#if PICO_ON_DEVICE
        const uint32_t t0 = platform::mono_us();
#endif
        for (uint32_t at = 0; at < n;) {
            const uint32_t k   = skip || n - at < kBatch ? n - at : kBatch;
            const uint32_t out = skip ? 1u : k;
            bind_piece(u, mix_l + at, mix_r + at);
            visit(u, [&](auto* c) { c->begin(out); });
            scan(next, k, u, skip);
            visit(u, [&](auto* c) { unit_end(*c, out); });
            at += k;
        }
#if PICO_ON_DEVICE
        // Замер на плате: время чипа в рендере.
        if (!skip) unit_us_[i] += platform::mono_us() - t0;
#else
        assert(i == 0 || next.pos == end_pos);
        end_pos = next.pos;
#endif
    }
    cursor_ = next;
    if (stalled_) starved_++;
}

void Player::skip(uint32_t n) {
    // Чипы считают один отсчёт, он никуда не идёт.
    int32_t sink[2] = {};
    if (feed_buf_ == nullptr) {
        batch(&sink[0], &sink[1], n, true);
        return;
    }
    // С подачей - шагами: буфер держит лишь несколько кадров.
    for (uint32_t at = 0; at < n;) {
        const uint32_t k = piece(n - at);
        fill(k);
        batch(&sink[0], &sink[1], k, true);
        ahead_  = ahead_ > k ? ahead_ - k : 0u;
        at     += k;
    }
}

// Время чипов с открытия, мс, при frames_ отсчётов: разность соседних строк
// против 5000 мс музыки - доля ядра по чипам.
void Player::log_units() const {
    char m[160];
    int len = std::snprintf(m, sizeof(m), "vgm: render ms at %" PRIu32 " s:", frames_ / kRate);
    for (uint32_t i = 0; i < info_.count && len > 0 && len < static_cast<int>(sizeof(m)); i++) {
        len += std::snprintf(m + len, sizeof(m) - static_cast<size_t>(len), " %s %" PRIu32, chip_name(info_.chips[i].kind), unit_us_[i] / 1000u);
    }
    debug_logf("%s\n", m);
}

bool Player::render_add(int32_t* mix_l, int32_t* mix_r, uint32_t n) {
    for (uint32_t at = 0; at < n;) {
        const uint32_t k = piece(n - at);
        if (feed_buf_ != nullptr) fill(k);
        batch(mix_l + at, mix_r + at, k, false);
        ahead_  = ahead_ > k ? ahead_ - k : 0u;
        at     += k;
    }
#if PICO_ON_DEVICE
    // Раз в 5 с музыки - время чипов в журнал.
    constexpr uint32_t kReportFrames  = 5u * kRate;
    const uint32_t was                = frames_ / kReportFrames;
    frames_                          += n;
    if (frames_ / kReportFrames != was) log_units();
#endif
    return !cursor_.ended;
}

} // namespace soundsinth::vgm
