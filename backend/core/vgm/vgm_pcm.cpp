// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_pcm.h"

#include "util/le_bytes.h"

namespace soundsinth::vgm {

namespace {

constexpr uint8_t kOkiRom   = 0x8b;
constexpr uint8_t kK539Rom  = 0x8c;
constexpr uint8_t kC140Rom  = 0x8d;
constexpr uint8_t kC352Rom  = 0x92;
constexpr uint8_t kMultiRom = 0x89;
constexpr uint8_t kYmzRom   = 0x86;
constexpr uint8_t kSetaRom  = 0x91;
constexpr uint8_t kGa20Rom  = 0x93;
constexpr uint8_t kK260Rom  = 0x8e;
constexpr uint8_t kSpcmRom  = 0x80;

uint8_t pcm_rom_read(void* ctx, uint32_t addr) {
    return static_cast<PcmRom*>(ctx)->byte(addr);
}

uint32_t pcm_rom_size(void* ctx) {
    return static_cast<PcmRom*>(ctx)->extent();
}

uint8_t pcm_rom_masked_read(void* ctx, uint32_t addr) {
    return static_cast<PcmRom*>(ctx)->masked(addr);
}

} // namespace

Okim6295Unit::Okim6295Unit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kOkiRom, u.spec.second} {
    const bool pin7 = spec.variant; // разряд 31 частоты в заголовке
    chip.init(spec.clock, pin7, {&pcm_rom_read, &rom});
}

void Okim6295Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        int32_t v[1];
        lerp.take(chip.rate(), v, [&](int32_t* s) { s[0] = chip.next(); });
        l[i] += v[0] * gain;
        r[i] += v[0] * gain;
    }
}

// Делитель - разряды 0-1 байта 0x94 заголовка.
constexpr uint32_t kOki6258DividerMask = 0x03u;

Okim6258Unit::Okim6258Unit(const Unit& u, const Blocks& b) : Unit(u), blocks(b) {
    chip.init(spec.clock, spec.flags & kOki6258DividerMask);
}

// "Играть" начинает блок данных с нулевого шага ADPCM. Под потоком очередь
// к этому месту пуста: хвост прежнего блока и байт команды, который чип
// ставит в очередь при запуске из стопа, сбили бы новый блок.
void Okim6258Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    reg8_write(*this, at, a, b);
    const bool play = (a & 0x7fu) == 0x00 && (b & 3u) == 2u;
    if (!play || !feeds()) return;
    chip.flush();
    // Поток только что пошёл: в журнале его начало бывает на 1-6 отсчётов
    // раньше "играть". Блок - с первого байта.
    if (stream.s.running && stream.s.target <= (kLead + kFresh) * stream.s.step) rewind();
}

void Okim6258Unit::rewind() {
    restart_pass(stream.s);
    stream.s.sent   = false;
    stream.s.target = kLead * stream.s.step;
}

void Okim6258Unit::stream_cmd(uint32_t at, const uint8_t* p) {
    const bool cut = stream.s.running && stream.s.remain > kLead; // прежний отрезок не доигран
    stream_command(stream, blocks, p, 0x17, spec.second, [&] { run_to(*this, at); });
    if (!feeds() || p[1] != stream.s.id || p[0] < 0x93) return;
    if (cut) chip.flush();
    if (p[0] != 0x94 && stream.s.running) rewind();
}

// Поток пишет в чип перед каждым отсчётом выхода, после записей журнала.
void Okim6258Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (stream.s.running) vgm::stream_tick(stream, blocks, [this](uint8_t v) { chip.write(stream.reg, v); });
        int32_t v[2];
        lerp.take(chip.rate(), v, [&](int32_t* s) { chip.next(s[0], s[1]); });
        l[i] += v[0] * gain;
        r[i] += v[1] * gain;
    }
}

K054539Unit::K054539Unit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kK539Rom, u.spec.second} {
    spec.clock = chips::k054539_input_clock(spec.clock);
    chip.init(spec.clock, spec.flags, {&pcm_rom_masked_read, &rom});
    set_span(*this, 384);
}

void K054539Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    box2_run(*this, box, [](void* c, int16_t* a, int16_t* b, uint32_t k) { static_cast<K054539*>(c)->generate(a, b, k); }, &chip, l, r, n);
}

C140Unit::C140Unit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kC140Rom, u.spec.second} {
    chip.init(spec.clock, spec.flags, {&pcm_rom_read, &rom});
}

void C140Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    lerp_run(*this, lerp, chip.rate(), chip, l, r, n);
}

X1010Unit::X1010Unit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kSetaRom, u.spec.second} {
    chip.init(spec.clock, {&pcm_rom_read, &rom});
}

void X1010Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    lerp_run(*this, lerp, chip.rate(), chip, l, r, n);
}

Ga20Unit::Ga20Unit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kGa20Rom, u.spec.second} {
    chip.init({&pcm_rom_read, &rom});
    set_span(*this, 4);
}

void Ga20Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    box1_run(*this, box, [](void* c, int16_t* o, uint32_t k) { static_cast<Ga20*>(c)->generate(o, k); }, &chip, l, r, n);
}

K053260Unit::K053260Unit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kK260Rom, u.spec.second} {
    chip.init(spec.clock, {&pcm_rom_read, &rom}, &pcm_rom_size);
    set_span(*this, 32);
}

void K053260Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    box2_run(*this, box, [](void* c, int16_t* a, int16_t* b, uint32_t k) { static_cast<K053260*>(c)->generate(a, b, k); }, &chip, l, r, n);
}

uint8_t RamSource::byte(void* ctx, uint32_t i) {
    RamSource& s = *static_cast<RamSource*>(ctx);
    return s.ptr != nullptr ? s.ptr[i] : s.blocks->pcm_byte(s.type, s.from + i, s.cur);
}

namespace {

// Вид чипа для команд: RF5C68 - 0xB0/0xC1, блок 0xC0, банк 1; RF5C164 -
// 0xB1/0xC2, блок 0xC1, банк 2.
template <class Core>
struct RicohIds;
template <>
struct RicohIds<Rf5c68> {
    static constexpr uint8_t kMem = 0xc1, kBlock = 0xc0, kBank = 0x01;
};
template <>
struct RicohIds<Rf5c164> {
    static constexpr uint8_t kMem = 0xc2, kBlock = 0xc1, kBank = 0x02;
};

using util::le24;

} // namespace

template <class Core>
void Rf5cUnit<Core>::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d) {
    run_to(*this, at);
    attach();
    if (cmd == RicohIds<Core>::kMem) {
        chip.mem_write(static_cast<uint32_t>(a | (b << 8)), d);
    } else {
        chip.write(a, b);
    }
}

template <class Core>
void Rf5cUnit<Core>::data_cmd(uint32_t at, const uint8_t* p, uint32_t len) {
    RamSource next{};
    uint32_t start = 0, size = 0;
    if (p[0] == fmt::kCmdDataBlock) {
        if (p[2] != RicohIds<Core>::kBlock) return;
        next.ptr = p + 9;
        start    = le16(p + 7);
        size     = len - 9u;
    } else {
        if ((p[2] & 0x7fu) != RicohIds<Core>::kBank) return;
        next.blocks = &blocks;
        next.type   = RicohIds<Core>::kBank;
        next.from   = le24(p + 3);
        start       = le24(p + 6);
        size        = le24(p + 9) != 0 ? le24(p + 9) : 0x1000000u;
        if (next.from >= blocks.pcm_bytes(next.type)) return;
    }
    run_to(*this, at);
    attach();
    slot      ^= 1u;
    src[slot]  = next;
    chip.write_ram(start, size, &RamSource::byte, &src[slot]);
}

template <class Core>
void Rf5cUnit<Core>::run(int32_t* l, int32_t* r, uint32_t n) {
    lerp_run(*this, lerp, chip.rate(), chip, l, r, n);
}

template struct Rf5cUnit<Rf5c68>;
template struct Rf5cUnit<Rf5c164>;

SegaPcmUnit::SegaPcmUnit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kSpcmRom, u.spec.second} {
    rom.fill    = 0x80;
    rom.outside = 0x80;
    chip.init(spec.flags, {&pcm_rom_read, &rom}, &pcm_rom_size);
}

void SegaPcmUnit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d) {
    run_to(*this, at);
    chip.write((static_cast<uint32_t>(b & 0x7fu) << 8) | a, d);
}

// 8 МГц (платы Hang-On) - 62500 Гц, быстрее выхода: среднее по площади.
void SegaPcmUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    const uint32_t rate = spec.clock / 128u;
    if (rate > kRate) {
        mean_run(*this, lerp, rate, chip, l, r, n);
    } else {
        lerp_run(*this, lerp, rate, chip, l, r, n);
    }
}

C352Unit::C352Unit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kC352Rom, u.spec.second} {
    chip.init({&pcm_rom_masked_read, &rom});
    // Делитель частоты из заголовка (байт 0xD6) - в четвёрках, 0 - 288.
    const uint32_t divider = spec.flags != 0 ? spec.flags * 4u : 288u;
    set_span(*this, divider);
}

void C352Unit::long_cmd(uint32_t at, const uint8_t* p) {
    run_to(*this, at);
    chip.write((static_cast<uint32_t>(p[1] & 0x7fu) << 8) | p[2], static_cast<uint16_t>((p[3] << 8) | p[4]));
}

void C352Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    wide2_run(*this, box, [](void* c, int32_t* a, int32_t* b, uint32_t k) { static_cast<C352*>(c)->generate(a, b, k); }, &chip, l, r, n);
}

MultiPcmUnit::MultiPcmUnit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kMultiRom, u.spec.second} {
    chip.init(spec.clock, {&pcm_rom_read, &rom}, &pcm_rom_masked_read);
    set_span(*this, 180);
}

void MultiPcmUnit::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d) {
    run_to(*this, at);
    if (cmd == 0xc3) {
        chip.bank(a & 0x7fu, static_cast<uint16_t>(b | (d << 8)));
    } else {
        chip.write(a & 0x7fu, b);
    }
}

void MultiPcmUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    wide2_run(*this, box, [](void* c, int32_t* a, int32_t* b, uint32_t k) { static_cast<MultiPcm*>(c)->generate(a, b, k); }, &chip, l, r, n);
}

Ymz280bUnit::Ymz280bUnit(const Unit& u, const Blocks& b) : Unit(u), rom{b, kYmzRom, u.spec.second} {
    chip.init(spec.clock, {&pcm_rom_read, &rom});
    set_span(*this, 192);
}

void Ymz280bUnit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    run_to(*this, at);
    chip.write(a, b);
}

void Ymz280bUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    wide2_run(*this, box, [](void* c, int32_t* a, int32_t* b, uint32_t k) { static_cast<Ymz280b*>(c)->generate(a, b, k); }, &chip, l, r, n);
}

} // namespace soundsinth::vgm
