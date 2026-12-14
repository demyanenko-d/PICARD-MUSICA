// SPDX-License-Identifier: MIT
#include "machine/nav/nav_run.h"

#include <algorithm>
#include <cstring>

#include "util/le_bytes.h"

#include "devices/bdi/disk.h"
#include "machine/nav/nav.h"
#include "machine/nav/nav_page.h"

namespace machine::nav {

using devices::bdi::kHobetaHead;
using util::le16;
using util::put_le16;

namespace {

constexpr uint8_t kSysvars[] = {
#include "machine/nav/sysvars48.inc"
};
constexpr uint32_t kSysvarsLow = 0x200; // 0x5B00-0x5CFF, за ним 0xFF00-0xFFFF
static_assert(sizeof(kSysvars) == kSysvarsLow + 0x100, "two blocks of the 48 BASIC image");

constexpr uint8_t kPortRom48 = 0x10; // ПЗУ 48, банк 0, экран 5
constexpr uint8_t kPortLock  = 0x20;
constexpr uint8_t kPortBanks = 0x1f;   // банк, экран, ПЗУ
constexpr uint16_t kBasicSp  = 0xff54; // над ним возврат из редактора в главный цикл бейсика
constexpr uint16_t kStackLow = 0xff40; // код ниже - стек бейсика цел
constexpr uint16_t kCodeLow  = 0x5d00; // ниже - переменные бейсика
static_assert(kSysvars[kSysvarsLow + 0x54] == 0xb4 && kSysvars[kSysvarsLow + 0x55] == 0x12, "0xFF54 holds the return from the editor to 0x12B4");

// Переменные 48 BASIC.
constexpr uint16_t kErrSp   = 0x5c3d;
constexpr uint16_t kKCur    = 0x5c5b;
constexpr uint16_t kELine   = 0x5c59;
constexpr uint16_t kWorksp  = 0x5c61; // за ним STKBOT, STKEND
constexpr uint16_t kVarsLow = 0x5b00;

// RANDOMIZE USR VAL "15619": REM : RUN "A: - токенами, как их кладёт редактор.
constexpr uint8_t kTrdosRun[] = {0xf9, 0xc0, 0xb0, '"', '1', '5', '6', '1', '9', '"', ':', 0xea, ':', 0xf7, '"', 'A', ':'};

using RunReg = page::RunReg;

// Заголовок SNA (27 байт): I, HL', DE', BC', AF', HL, DE, BC, IY, IX, IFF2
// (разряд 2), R, AF, SP, IM, бордюр.
enum : uint32_t {
    kSnaI      = 0,
    kSnaHl2    = 1,
    kSnaDe2    = 3,
    kSnaBc2    = 5,
    kSnaAf2    = 7,
    kSnaHl     = 9,
    kSnaDe     = 11,
    kSnaBc     = 13,
    kSnaIy     = 15,
    kSnaIx     = 17,
    kSnaIff2   = 19,
    kSnaR      = 20,
    kSnaAf     = 21,
    kSnaSp     = 23,
    kSnaIm     = 25,
    kSnaBorder = 26,
};
static_assert(kSnaBorder + 1 == kSnaHead, "the SNA header is 27 bytes");
constexpr uint8_t kSnaIff2Bit = 0x04u;

// Регистры бейсика после сброса: HL' калькулятора, IY на системные
// переменные, I ПЗУ 48, белый бордюр.
constexpr uint16_t kCalcHl2    = 0x2758;
constexpr uint16_t kSysvarsIy  = 0x5c3a;
constexpr uint8_t kRomI        = 0x3f;
constexpr uint8_t kWhiteBorder = 7;

// Знак имени прописным (fold), для сравнения расширений.
char up(char c) {
    return static_cast<char>(fold(static_cast<uint8_t>(c)));
}

} // namespace

RunKind run_kind(const char* name, uint32_t size) {
    const char* const dot = std::strrchr(name, '.');
    if (dot == nullptr) return RunKind::None;
    if (up(dot[1]) == 'S' && up(dot[2]) == 'N' && up(dot[3]) == 'A' && dot[4] == 0) {
        if (size == kSna48Bytes) return RunKind::Sna48;
        if (size == kSna128Bytes || size == kSna128Bytes2) return RunKind::Sna128;
        return RunKind::None;
    }
    if (dot[1] == '$' && up(dot[2]) == 'C' && dot[3] == 0 && size > kHobetaHead) return RunKind::Code;
    return RunKind::None;
}

void RunPlan::add(RunSrc from, uint32_t src, uint32_t len, uint16_t dest, uint8_t port) {
    seg_[segs_++] = Seg{from, src, len, dest, port};
}

// Адрес запуска - под SP: его снимет RETN навигатора.
bool RunPlan::push_pc(uint16_t sp, uint16_t pc, uint8_t port) {
    const auto at = static_cast<uint16_t>(sp - 2u);
    if (at < 0x4000u || at == 0xffffu) return false;
    pc_ = pc;
    add(RunSrc::Pc, 0, 2, at, port);
    put_le16(regs_ + RunReg::Sp, at);
    return true;
}

page::Result RunPlan::open(RunKind kind, const uint8_t* head, const uint8_t* tail, uint32_t size, uint8_t port_7ffd) {
    clear();
    const bool locked = (port_7ffd & kPortLock) != 0;
    if (kind == RunKind::Code) return open_code(head, size, port_7ffd);
    if (kind != RunKind::Sna48 && kind != RunKind::Sna128) return page::Fail;
    regs_[RunReg::I] = head[kSnaI];
    static constexpr struct {
        uint32_t from;
        uint32_t to;
    } kWords[] = {{kSnaHl2, RunReg::Hl2}, {kSnaDe2, RunReg::De2}, {kSnaBc2, RunReg::Bc2}, {kSnaAf2, RunReg::Af2}, {kSnaHl, RunReg::Hl},
                  {kSnaDe, RunReg::De},   {kSnaBc, RunReg::Bc},   {kSnaIy, RunReg::Iy},   {kSnaIx, RunReg::Ix},   {kSnaAf, RunReg::Af}};
    for (const auto& w : kWords) {
        put_le16(regs_ + w.to, le16(head + w.from));
    }
    regs_[RunReg::Iff]    = (head[kSnaIff2] & kSnaIff2Bit) != 0 ? 1u : 0u;
    regs_[RunReg::R]      = head[kSnaR];
    const uint16_t sp     = le16(head + kSnaSp);
    regs_[RunReg::Im]     = head[kSnaIm] & 3u;
    regs_[RunReg::Border] = head[kSnaBorder] & 7u;
    if (kind == RunKind::Sna48) {
        // Адрес запуска уже на стеке программы. 7FFD - как у машины 48K.
        if (locked && (port_7ffd & kPortBanks & ~0x08u) != kPortRom48) return page::Locked;
        add(RunSrc::File, kSnaHead, 0xc000, 0x4000, kPortRom48);
        put_le16(regs_ + RunReg::Sp, sp);
        regs_[RunReg::Port] = kPortRom48 | kPortLock;
        return page::Ok;
    }
    // SNA 128K: за 48K - PC, 7FFD, флаг TR-DOS, затем банки по возрастанию,
    // кроме 5, 2 и банка 0xC000.
    if (locked) return page::Locked;
    const uint8_t last = tail[2];
    const uint8_t top  = last & 7u;
    const auto port    = [last](uint32_t bank) { return static_cast<uint8_t>((last & kPortBanks & ~7u) | bank); };
    add(RunSrc::File, kSnaHead, 0x4000, 0x4000, port(top));
    add(RunSrc::File, kSnaHead + 0x4000, 0x4000, 0x8000, port(top));
    add(RunSrc::File, kSnaHead + 0x8000, 0x4000, 0xc000, port(top));
    uint32_t at = kSna48Bytes + 4;
    for (uint32_t b = 0; b < 8; b++) {
        if (b == 2 || b == 5 || b == top) continue;
        add(RunSrc::File, at, 0x4000, 0xc000, port(b));
        at += 0x4000;
    }
    if (at != size || !push_pc(sp, le16(tail), port(top))) return page::Fail;
    regs_[RunReg::Port] = last;
    return page::Ok;
}

// Hobeta: имя, тип, адрес, длина, секторов, сумма; данные за 17 байтами.
page::Result RunPlan::open_code(const uint8_t* head, uint32_t size, uint8_t port_7ffd) {
    if (size <= kHobetaHead || head[8] != 'C') return page::Fail;
    uint8_t port = 0;
    if (const page::Result r = plan_basic_after_reset(port_7ffd, port); r != page::Ok) return r;
    const uint16_t start = le16(head + 9);
    const uint32_t avail = size - kHobetaHead;
    uint32_t len         = le16(head + 11);
    if (len == 0 || len > avail) len = avail;
    const uint32_t end = start + len;
    if (start < 0x4000u || end > 0x10000u) return page::Fail;
    uint16_t sp = kBasicSp;
    if (end > kStackLow) {
        if (start < kCodeLow) return page::Fail;
        sp = start;
    }
    add(RunSrc::File, kHobetaHead, len, start, port);
    if (!push_pc(sp, start, port)) return page::Fail;
    put_le16(regs_ + RunReg::Bc, start); // как у USR
    return page::Ok;
}

// Бейсик после сброса: образ переменных, регистры как в главном цикле. Ответ
// - Ok или Locked; port - 7FFD на время кусков.
page::Result RunPlan::plan_basic_after_reset(uint8_t port_7ffd, uint8_t& port) {
    // При закрытом 7FFD ПЗУ остаётся как есть: годится только ПЗУ 48.
    const bool locked = (port_7ffd & kPortLock) != 0;
    if (locked && (port_7ffd & kPortRom48) == 0) return page::Locked;
    port = locked ? port_7ffd : kPortRom48;
    add(RunSrc::Sysvars, 0, kSysvarsLow, kVarsLow, port);
    add(RunSrc::Sysvars, kSysvarsLow, 0x100, 0xff00, port);
    put_le16(regs_ + RunReg::Hl2, kCalcHl2);
    put_le16(regs_ + RunReg::Iy, kSysvarsIy);
    regs_[RunReg::I]      = kRomI;
    regs_[RunReg::Im]     = 1;
    regs_[RunReg::Iff]    = 1;
    regs_[RunReg::Border] = kWhiteBorder;
    regs_[RunReg::Port]   = port;
    return page::Ok;
}

page::Result RunPlan::open_basic(const char* name, uint8_t port_7ffd) {
    clear();
    const size_t n = std::strlen(name);
    if (n == 0 || n > 8 || sizeof(kTrdosRun) + n + 1 > sizeof(line_)) return page::Fail;
    uint8_t port = 0;
    if (const page::Result r = plan_basic_after_reset(port_7ffd, port); r != page::Ok) return r;
    std::memcpy(line_, kTrdosRun, sizeof(kTrdosRun));
    std::copy_n(name, n, line_ + sizeof(kTrdosRun)); // строка бейсика: без нуля
    line_[sizeof(kTrdosRun) + n] = '"';
    line_len_                    = static_cast<uint8_t>(sizeof(kTrdosRun) + n + 1);
    put_le16(regs_ + RunReg::Sp, kBasicSp); // RETN снимает 0x12B4
    return page::Ok;
}

namespace {
// Кусков на отрезок len: вверх до целого page::kRunChunk.
int parts(uint32_t len) {
    return static_cast<int>((len + page::kRunChunk - 1) / page::kRunChunk);
}
} // namespace

int RunPlan::chunks() const {
    int n = 0;
    for (int s = 0; s < segs_; s++) {
        n += parts(seg_[s].len);
    }
    return n;
}

RunChunk RunPlan::chunk(int i) const {
    for (int s = 0; s < segs_; s++) {
        const Seg& g = seg_[s];
        const int n  = parts(g.len);
        if (i >= n) {
            i -= n;
            continue;
        }
        const uint32_t off = static_cast<uint32_t>(i) * page::kRunChunk;
        const uint32_t len = g.len - off < page::kRunChunk ? g.len - off : page::kRunChunk;
        return RunChunk{g.from, g.src + off, static_cast<uint16_t>(len), static_cast<uint16_t>(g.dest + off), g.port};
    }
    return RunChunk{};
}

void RunPlan::fill(const RunChunk& c, uint8_t* dst) const {
    if (c.from == RunSrc::Sysvars) std::memcpy(dst, kSysvars + c.src, c.len);
    if (c.from == RunSrc::Pc) put_le16(dst, pc_);
    // Кусок переменных с kVarsLow несёт и строку редактора, если она есть.
    if (c.from == RunSrc::Sysvars && c.dest == kVarsLow && line_len_ != 0) patch_editor_line(dst);
}

// Строка редактора в куске переменных dst (с kVarsLow): команда, 0x0D,
// 0x80; рабочая область и стек калькулятора - за ней. ERR_SP - уровня
// главного цикла, как после выхода из редактора.
void RunPlan::patch_editor_line(uint8_t* dst) const {
    const auto at        = [dst](uint16_t a) { return dst + (a - kVarsLow); };
    const uint16_t eline = le16(at(kELine));
    const auto end       = static_cast<uint16_t>(eline + line_len_);
    static_assert((kSysvars[kELine - kVarsLow] | kSysvars[kELine - kVarsLow + 1] << 8) + sizeof(line_) + 2 <= kCodeLow,
                  "the editor line of the template stays below 0x5D00");
    std::memcpy(at(eline), line_, line_len_);
    *at(end)     = 0x0d;
    *at(end + 1) = 0x80;
    for (uint16_t v = kWorksp; v <= kWorksp + 4; v += 2) {
        put_le16(at(v), end + 2u);
    }
    put_le16(at(kKCur), end);
    put_le16(at(kErrSp), kBasicSp);
}

void RunPlan::regs(uint8_t* out) const {
    std::memcpy(out, regs_, sizeof(regs_));
}

} // namespace machine::nav
