// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_wave.h"

namespace soundsinth::vgm {

namespace {

constexpr uint8_t kNesRam = 0xc2;

// КИХ прореживания 176400 -> 44100 Гц (PokeyHwOut): окно Кайзера, бета 7,
// срез 22.05 кГц; сумма 32768. -0.5 дБ на 18 кГц, -2.1 на 20, -28 с 26 кГц.
constexpr int16_t kPokeyFir[PokeyHwOut::kTaps] = {
    -1,   -4,   -6,   -4,    6,     20,   28,   15,   -20,  -63,  -80,  -42,  52,   153,  186,  93,    -112,  -322, -383, -188, 222, 634,
    751,  369,  -442, -1290, -1586, -830, 1096, 3777, 6377, 7977, 7979, 6377, 3777, 1096, -830, -1586, -1290, -442, 369,  751,  634, 222,
    -188, -383, -322, -112,  93,    186,  153,  52,   -42,  -80,  -63,  -20,  15,   28,   20,   6,     -4,    -6,   -4,   -1,
};
static_assert(sizeof(kPokeyFir) / sizeof(kPokeyFir[0]) == PokeyHwOut::kTaps);

// Память DMC 0x8000-0xFFFF; запись, ушедшая за 0xFFFF, продолжается с 0x8000.
uint8_t nes_read(void* ctx, uint32_t addr) {
    NesApuUnit& n     = *static_cast<NesApuUnit*>(ctx);
    const RomBlock* b = n.blocks.rom_find(kNesRam, n.spec.second, addr, n.last);
    const uint32_t a  = b != nullptr ? addr : addr + 0x8000u;
    if (b == nullptr) b = n.blocks.rom_find(kNesRam, n.spec.second, a, n.last);
    return b != nullptr ? n.blocks.data[b->file_offset + (a - b->start)] : uint8_t{0};
}

// Чип со стерео в 32 разрядах на частоте выхода (HuC6280, WonderSwan):
// отсчёты прямо в сумму шины.
template <class Chip>
void wide_add(Unit& u, Chip& chip, int32_t* l, int32_t* r, uint32_t n) {
    int32_t* const sl = u.sc->wide[0];
    int32_t* const sr = u.sc->wide[1];
    chip.generate(sl, sr, n);
    for (uint32_t i = 0; i < n; i++) {
        l[i] += sl[i] * u.gain;
        r[i] += sr[i] * u.gain;
    }
}

} // namespace

NesApuUnit::NesApuUnit(const Unit& u, const Blocks& b) : Unit(u), blocks(b) {
    const bool fds = spec.variant;
    chip.init(spec.clock, fds, {&nes_read, this});
    set_span(*this, 4);
}

void NesApuUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    box1_run(*this, box, [](void* c, int16_t* o, uint32_t k) { static_cast<NesApu*>(c)->generate(o, k); }, &chip, l, r, n);
}

void Huc6280Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    run_to(*this, at);
    chip.write(a & 0x0fu, b);
}

void Huc6280Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    wide_add(*this, chip, l, r, n);
}

void DmgUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    box2_run(*this, box, [](void* c, int16_t* a, int16_t* b, uint32_t k) { static_cast<GbApu*>(c)->generate(a, b, k); }, &chip, l, r, n);
}

void VsuUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    lerp_run(*this, lerp, chip.rate(), chip, l, r, n);
}

void WonderSwanUnit::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d) {
    run_to(*this, at);
    if (cmd == 0xc6) {
        chip.ram((static_cast<uint32_t>(a & 0x7fu) << 8) | b, d);
    } else {
        chip.write(static_cast<uint8_t>(0x80u | (a & 0x7fu)), b);
    }
}

void WonderSwanUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    wide_add(*this, chip, l, r, n);
}

template <class C>
PokeyBaseUnit<C>::PokeyBaseUnit(const Unit& u, const Blocks&) : Unit(u) {
    chip.init();
    // Такты записей - как у VGMPlay. Он выполняет команды момента k перед
    // отсчётом k - 1, а первый отсчёт чипа выдаёт без хода времени. Поэтому
    // чип стоит отсчёт выхода и ещё такт, звуча текущим уровнем.
    pre_write_rest  = spec.clock + kRate;
    rest_is_initial = true;
    if constexpr (kHw) out.recip = spec.clock != 0 ? (uint64_t{1} << 34) / spec.clock : 0u;
}

// Время - в 1/44100 такта: отсчёт выхода - ровно clock таких долей, без
// накопления ошибки (фаза шума зависит от такта записи).
template <class C>
void PokeyBaseUnit<C>::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    run_to(*this, at);
    // Как у VGMPlay, запись действует со следующей границы такта: начатый
    // такт доигрывает со старым уровнем.
    if (span_rest != 0) {
        const uint32_t done = span_ticks * kRate - span_rest;
        const uint32_t part = done % kRate;
        pre_write_level     = chip.level();
        pre_write_rest      = part != 0 ? kRate - part : 0u;
        chip.advance(done / kRate + (part != 0 ? 1u : 0u));
    } else if (span_ticks != 0) {
        chip.advance(span_ticks);
    }
    span_ticks = 0;
    span_rest  = 0;
    chip.write(a & 0x7fu, b);
}

template <class C>
int64_t PokeyBaseUnit<C>::take(uint32_t need) {
    int64_t acc = 0;
    while (need != 0) {
        if (pre_write_rest != 0) {
            const uint32_t part  = need < pre_write_rest ? need : pre_write_rest;
            acc                 += static_cast<int64_t>(rest_is_initial ? chip.level() : pre_write_level) * part;
            pre_write_rest      -= part;
            need                -= part;
            rest_is_initial      = rest_is_initial && pre_write_rest != 0;
            continue;
        }
        if (span_rest == 0) {
            chip.advance(span_ticks);
            span_ticks = chip.start();
            span_rest  = span_ticks * kRate;
        }
        const uint32_t part  = need < span_rest ? need : span_rest;
        acc                 += static_cast<int64_t>(chip.level()) * part;
        span_rest           -= part;
        need                -= part;
    }
    return acc;
}

template <class C>
SOUNDSINTH_ALWAYS_INLINE int32_t PokeyBaseUnit<C>::hw_sample() {
    if constexpr (!kHw) {
        return 0; // явный экземпляр Pokey: окна и фильтра нет
    } else {
        // Четверти отсчёта: границы - доли clock * k / 4, без накопления ошибки.
        uint32_t from = 0;
        for (uint32_t k = 1; k <= 4; ++k) {
            const uint32_t to = static_cast<uint32_t>(static_cast<uint64_t>(spec.clock) * k / 4u);
            const auto level  = static_cast<int32_t>(static_cast<uint64_t>(take(to - from)) * out.recip >> 32);
            from              = to;
            out.hist[out.pos] = out.hist[out.pos + PokeyHwOut::kTaps] = level;
            out.pos                                                   = (out.pos + 1u) % PokeyHwOut::kTaps;
        }
        // Окно - последние kTaps четвертей подряд с out.pos; отводы симметричны.
        const int32_t* x = out.hist + out.pos;
        int32_t y        = 0;
        for (uint32_t j = 0; j < PokeyHwOut::kTaps / 2; ++j) {
            y += kPokeyFir[j] * (x[j] + x[PokeyHwOut::kTaps - 1u - j]);
        }
        y      >>= 15;
        out.dc  += ((static_cast<int64_t>(y) << 16) - out.dc) * 6 >> 11; // 44100 * 6 / 2048 / 2pi: 20.6 Гц
        return y - static_cast<int32_t>(out.dc >> 16);
    }
}

template <class C>
void PokeyBaseUnit<C>::run(int32_t* l, int32_t* r, uint32_t n) {
    if (spec.clock == 0) return; // чип с нулевой частотой не заводится
    for (uint32_t i = 0; i < n; i++) {
        int32_t v = 0;
        if constexpr (kHw) {
            v = hw_sample() * gain;
        } else {
            v = static_cast<int32_t>(take(spec.clock) * gain / spec.clock);
        }
        const bool sap_pair = spec.variant; // пара POKEY по сторонам (SAP)
        if (!sap_pair || !spec.second) l[i] += v;
        if (!sap_pair || spec.second) r[i] += v;
    }
}

template struct PokeyBaseUnit<Pokey>;
template struct PokeyBaseUnit<PokeyHw>;

} // namespace soundsinth::vgm
