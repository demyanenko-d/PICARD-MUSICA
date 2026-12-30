// SPDX-License-Identifier: MIT
#include "core/chiptune/sndh.h"

#include <cstring>
#include <iterator>
#include <new>

#include "platform/compiler.h"
#include "core/chips/ay_chip.h"
#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

namespace {

// Входы ПЗУ TOS: адреса - как у psgplay (драйверы читают таблицу векторов
// как данные); исполнение по ним перехватывает машина (tos). BIOS у psgplay
// нет: его вектор - общая заглушка RTE, а вызов BIOS машина узнаёт по
// команде TRAP #13 перед адресом возврата.
constexpr uint32_t kGemdos = 0xe000ba, kXbios = 0xe000c8, kVbl = 0xe002f2;
constexpr uint32_t kTimerVec[4]     = {0xe00318, 0xe00380, 0xe003e8, 0xe00450}; // A, B, C, D
constexpr uint32_t kTimerChannel[4] = {13, 8, 5, 4};
constexpr uint32_t kStop            = 0xfa0100; // адрес возврата INIT и PLAY
// Четыре буквы метки (cookie TOS) старшей первой.
constexpr uint32_t fourcc(const char (&t)[5]) {
    return static_cast<uint32_t>(t[0]) << 24 | static_cast<uint32_t>(t[1]) << 16 | static_cast<uint32_t>(t[2]) << 8 | static_cast<uint32_t>(t[3]);
}
constexpr uint16_t kTrap13   = 0x4e4d;   // код TRAP #13 (BIOS) перед адресом возврата
constexpr uint32_t kNoSource = 5;        // не прерывание VBL или таймера
constexpr uint32_t kRte      = 0xe000b8; // заглушка векторов в ПЗУ: RTE (адрес - как у psgplay)
constexpr uint32_t kRom      = 0xe00000; // ПЗУ TOS: заголовок ОС
// Начало заголовка ОС (OSHEADER): bra.s, версия TOS 1.62 (как у psgplay),
// адрес сброса, начало ОС. Первые 8 байт ST видит и с адреса 0.
constexpr uint8_t kRomHead[16]    = {0x60, 0x2e, 0x01, 0x62, 0x00, 0xe0, 0x00, 0x30, 0x00, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
constexpr uint32_t kScreen        = 0xf8000;
constexpr uint32_t kSsp           = Sndh::kLoad - 0x10;
constexpr uint32_t kUsp           = Sndh::kLoad - 0x2000;
constexpr uint32_t kInitSecs      = 4;      // INIT дольше - файл не играется
constexpr uint32_t kMaxSecs       = 3600;   // длина из FRMS больше - испорченная
constexpr uint32_t kServiceCycles = 65536;  // тактов INIT между обслуживаниями шины
constexpr uint32_t kVblCycles     = 160256; // 313 строк по 512 тактов
constexpr uint32_t kPlayStub      = 0x780;  // обработчик прерывания PLAY в ОЗУ
constexpr uint32_t kCookies       = 0x900;  // cookie jar на 16 записей
constexpr uint32_t kVblQueue      = 0x980;  // очередь VBL на 4 записи (пустая)
constexpr uint32_t kHzCycles      = Sndh::kCpuHz / 200;
// Порты: YM2149, звук DMA STE и Microwire (данные, маска), MFP 68901 (на
// нечётных адресах), ACIA клавиатуры, видео.
constexpr uint32_t kYmBase  = 0xff8800;
constexpr uint32_t kYmEnd   = 0xff8900;
constexpr uint32_t kDmaBase = 0xff8900;
// Регистры DMA STE (номер слова от kDmaBase): управление, адреса начала и
// конца (по три байта), режим. Разряды: пуск, повтор; режим - частота в
// двух младших, моно в старшем.
constexpr uint32_t kDmaCtrl      = 0;
constexpr uint32_t kDmaStartHi   = 1;
constexpr uint32_t kDmaEndHi     = 7;
constexpr uint32_t kDmaMode      = 16;
constexpr uint8_t kDmaCtrlPlay   = 0x01u;
constexpr uint8_t kDmaCtrlRepeat = 0x02u;
constexpr uint8_t kDmaModeRate   = 0x03u;
constexpr uint8_t kDmaModeMono   = 0x80u;
// Номера векторов 68000: trap #1 (GEMDOS), trap #14 (XBIOS), уровень 4
// (VBL), начало векторов MFP; RTE ставится на 2..kVecRteEnd - 1.
constexpr uint32_t kVecTrap1  = 33;
constexpr uint32_t kVecTrap14 = 46;
constexpr uint32_t kVecVbl    = 28;
constexpr uint32_t kVecMfp    = 0x40;
constexpr uint32_t kVecRteEnd = 0x13c / 4;
// Системные переменные TOS, которые читают драйверы.
constexpr uint32_t kTosPhystop  = 0x42e;
constexpr uint32_t kTosMembot   = 0x432;
constexpr uint32_t kTosVbasAd   = 0x44e;
constexpr uint32_t kTosNvbls    = 0x454;
constexpr uint32_t kTosVblQueue = 0x456;
constexpr uint32_t kTosFrclock  = 0x466;
constexpr uint32_t kTosHz200    = 0x4ba;
constexpr uint32_t kTosSysbase  = 0x4f2;
constexpr uint32_t kTosPCookies = 0x5a0;
// Разряды IER/IPR MFP: таймер A (событийный счёт - конец кадра DMA) и
// GPIP7 (конец кадра DMA, моно-монитор).
constexpr uint16_t kMfpIntTimerA = 0x2000u;
constexpr uint16_t kMfpIntGpip7  = 0x8000u;
constexpr uint32_t kMwData       = 0xff8922;
constexpr uint32_t kMwDataLow    = 0xff8923; // запись младшего байта данных начинает передачу
constexpr uint32_t kMwMask       = 0xff8924;
constexpr uint32_t kMwEnd        = 0xff8926;
constexpr uint32_t kMfpBase      = 0xfffa00;
constexpr uint32_t kMfpFirst     = 0xfffa01;
constexpr uint32_t kMfpEnd       = 0xfffa40;
constexpr uint32_t kAciaKbd      = 0xfffc00;
constexpr uint32_t kVideoBase    = 0xff8200;
constexpr uint32_t kSyncMode     = 0xff820a; // разряд 1: 1 - 50 Гц (PAL)
constexpr uint32_t kVideoEnd     = 0xff8300;
// Регистры MFP по номеру (адрес kMfpFirst + 2 * номер).
enum MfpReg : uint32_t {
    kGpip,
    kAer,
    kDdr,
    kIera,
    kIerb,
    kIpra,
    kIprb,
    kIsra,
    kIsrb,
    kImra,
    kImrb,
    kVr,
    kTacr,
    kTbcr,
    kTcdcr,
    kTadr,
    kTbdr,
    kTcdr,
    kTddr,
    kTsr = 22
};
constexpr uint8_t kVrSoftEoi = 0x08; // VR разряд S: конец прерывания программой
// Уровни прерываний 68000: MFP и VBL.
constexpr uint32_t kIplMfp = 6;
constexpr uint32_t kIplVbl = 4;

// Старший взведённый разряд; v != 0.
uint32_t top_bit(uint16_t v) {
    uint32_t b = 15;
    while ((v >> b & 1u) == 0) {
        --b;
    }
    return b;
}
using namespace vgm::fmt; // kCmdSteDma - отсчёт DMA или громкость LMC1992
// Отсчёт DMA на частоте r (0 - 6258 Гц .. 3 - 50066 Гц): 8 * 5 * 2^(3-r)
// тактов звука 2002653 Гц (кварц 8010613 / 4, как у psgplay) - в тактах
// 68000, Q16.
constexpr uint64_t dma_step(uint32_t r) {
    return ((8ull * (5u << (3u - r)) * Sndh::kCpuHz) << 16) / Sndh::kYmHz;
}
constexpr uint64_t kDmaStep[4] = {dma_step(0), dma_step(1), dma_step(2), dma_step(3)};
// Такты Q16 от начала периода - в 1/32 отсчёта выхода: множитель, сдвиг 40.
constexpr uint64_t kDmaToOut = (static_cast<uint64_t>(kLogRate) * 32u << 40) / (static_cast<uint64_t>(Sndh::kCpuHz) << 16);
constexpr uint32_t kDmaMask  = 0x3fffff; // адрес DMA: 22 разряда
// Предделители MFP по коду 1-7.
constexpr uint32_t kPre[8] = {0, 4, 10, 16, 50, 64, 100, 200};

bool is(const uint8_t* p, const char* tag) {
    return std::memcmp(p, tag, std::strlen(tag)) == 0;
}

bool digit(uint8_t c) {
    return c >= '0' && c <= '9';
}

uint32_t number(const uint8_t* p, const uint8_t* end) {
    uint32_t v = 0;
    for (; p < end && digit(*p); ++p) {
        v = v * 10u + static_cast<uint32_t>(*p - '0');
    }
    return v;
}

// Строка тега до нуля; позиция - за нулём.
uint32_t text(const uint8_t* d, uint32_t at, uint32_t end, char* out, uint32_t cap) {
    uint32_t n = 0;
    while (at < end && d[at] != 0) {
        if (out != nullptr && n + 1u < cap) out[n++] = static_cast<char>(d[at]);
        ++at;
    }
    if (out != nullptr) out[n] = '\0';
    return at + 1u;
}

// Вызовы TOS по номерам функций (что эмулируется).
enum GemdosFn : uint16_t { Super = 0x20, Sversion = 0x30, Malloc = 0x48 };
enum BiosFn : uint16_t { Setexc = 5 };
enum XbiosFn : uint16_t {
    Physbase = 2,
    Logbase  = 3,
    Mfpint   = 13,
    Jdisint  = 26,
    Jenabint = 27,
    Giaccess = 28,
    Offgibit = 29,
    Ongibit  = 30,
    Xbtimer  = 31,
    Dosound  = 32,
    Supexec  = 38
};
} // namespace

bool Sndh::sniff(const uint8_t* d, uint32_t size) {
    return size >= 20 && std::memcmp(d + 12, "SNDH", 4) == 0;
}

uint32_t Sndh::ram_need(uint32_t size) {
    const uint32_t need = (kLoad + size + 0x40000u + 0xffffu) & ~0xffffu;
    if (need > kRamMax) return 0;
    return need < 0x100000u ? 0x100000u : need;
}

SOUNDSINTH_COLD void Sndh::header(const uint8_t* d, uint32_t size) {
    const uint32_t end = size < 0x1000u ? size : 0x1000u;
    uint32_t at        = 16;
    while (at + 4u <= end) {
        const uint8_t* p = d + at;
        if (is(p, "HDNS")) break;
        if (is(p, "TITL")) {
            at = text(d, at + 4u, end, title_, kTextBytes);
        } else if (is(p, "COMM")) {
            at = text(d, at + 4u, end, composer_, kTextBytes);
        } else if (is(p, "YEAR")) {
            at = text(d, at + 4u, end, year_, kTextBytes);
        } else if (is(p, "RIPP") || is(p, "CONV") || is(p, "FLAG")) {
            at = text(d, at + 4u, end, nullptr, 0);
        } else if (is(p, "##") && digit(p[2]) && digit(p[3])) {
            subs_  = number(p + 2, p + 4);
            at    += 4;
        } else if (is(p, "!#") && digit(p[2])) {
            def_sub_ = number(p + 2, d + end);
            at       = text(d, at, end, nullptr, 0);
        } else if ((is(p, "TA") || is(p, "TB") || is(p, "TC") || is(p, "TD") || is(p, "!V")) && digit(p[2])) {
            rate_    = number(p + 2, d + end);
            play_on_ = p[0] == '!' ? 4u : static_cast<uint32_t>(p[1] - 'A');
            at       = text(d, at, end, nullptr, 0);
        } else if (is(p, "TIME")) {
            at += 4;
            for (uint32_t i = 0; i < subs_ && at + 2u <= end; ++i, at += 2) {
                if (i < kMaxSongs) time_s_[i] = static_cast<uint32_t>(d[at] << 8 | d[at + 1u]);
            }
        } else if (is(p, "FRMS")) {
            at += 4;
            for (uint32_t i = 0; i < subs_ && at + 4u <= end; ++i, at += 4) {
                if (i < kMaxSongs) frames_[i] = static_cast<uint32_t>(d[at] << 24 | d[at + 1u] << 16 | d[at + 2u] << 8 | d[at + 3u]);
            }
        } else {
            ++at;
        }
    }
}

SOUNDSINTH_COLD bool Sndh::open(const uint8_t* d, uint32_t size, uint8_t* ram, uint32_t ram_bytes, int32_t sub, util::ServiceFn service, void* user) {
    new (this) Sndh();
    if (!sniff(d, size) || ram_bytes < ram_need(size) || ram_need(size) == 0) return false;
    ram_ = ram;
    // Кусками: между ними обслуживается шина.
    constexpr uint32_t kStep = 0x10000;
    static_assert(kLoad % kStep == 0, "the file starts on a piece boundary");
    for (uint32_t at = 0; at < ram_bytes; at += kStep) {
        const uint32_t n = ram_bytes - at < kStep ? ram_bytes - at : kStep;
        if (at >= kLoad && at < kLoad + size) {
            const uint32_t c = kLoad + size - at < n ? kLoad + size - at : n;
            std::memcpy(ram + at, d + (at - kLoad), c);
            std::memset(ram + at + c, 0, n - c);
        } else {
            std::memset(ram + at, 0, n);
        }
        if (service != nullptr) service(user);
    }
    header(d, size);
    if (subs_ == 0 || subs_ > 99) subs_ = 1;
    sub_ = sub >= 1 ? static_cast<uint32_t>(sub) : def_sub_;
    if (sub_ == 0 || sub_ > subs_) sub_ = 1;
    if (rate_ == 0 || rate_ > 1000) rate_ = 50;
    boot_tos(ram_bytes, size);
    if (!run_init(service, user)) return false;
    setup_play();
    return true;
}

// Машина после загрузки TOS: процессор, векторы, обработчик PLAY,
// системные переменные, cookie jar, стеки и таймеры.
SOUNDSINTH_COLD void Sndh::boot_tos(uint32_t ram_bytes, uint32_t size) {
    cpu_.reset();
    cpu_.ram       = ram_;
    cpu_.ram_bytes = ram_bytes;
    cpu_.bus       = {this, &Sndh::read8, &Sndh::write8, &Sndh::write16, &Sndh::ack};
    cpu_.stop_pc   = kStop;
    cpu_.hook_from = kRom;
    cpu_.hook_span = 0x40000u;
    cpu_.hook      = &Sndh::tos;
    cpu_.watch     = &Sndh::dma_watch;
    // Векторы - на RTE, ловушки TOS - на вызовы машины.
    for (uint32_t v = 2; v < kVecRteEnd; ++v) { // 0x8-0x138, как у psgplay; выше - нули
        cpu_.w32(v * 4u, kRte);
    }
    cpu_.w32(kVecTrap1 * 4u, kGemdos);
    cpu_.w32(kVecTrap14 * 4u, kXbios);
    cpu_.w32(kVecVbl * 4u, kVbl);
    for (uint32_t i = 0; i < 4; ++i) {
        cpu_.w32((kVecMfp | kTimerChannel[i]) * 4u, kTimerVec[i]);
    }
    // Обработчик PLAY: маска 2 (прерывания эффектов проходят), регистры
    // сохранены, jsr PLAY, снятие бита обслуживания таймера (после PLAY, как
    // у psgplay; нужно при VR.S), RTE. Слова: move #$2200,sr /
    // movem.l d0-d7/a0-a6,-(sp) / jsr PLAY / bclr #n,ISRA|ISRB.w /
    // movem.l (sp)+,d0-d7/a0-a6 / rte. От VBL вместо bclr - три nop.
    uint16_t stub[] = {0x46fc, 0x2200, 0x48e7, 0xfffe, 0x4eb9, (kLoad + 8u) >> 16, (kLoad + 8u) & 0xffffu, 0x4e71, 0x4e71, 0x4e71, 0x4cdf, 0x7fff, 0x4e73};
    if (play_on_ < 4) {
        const uint32_t ch = kTimerChannel[play_on_];
        stub[7]           = 0x08b8;
        stub[8]           = static_cast<uint16_t>(ch & 7u);
        stub[9]           = ch >= 8 ? 0xfa0fu : 0xfa11u;
    }
    for (uint32_t i = 0; i < std::size(stub); ++i) {
        cpu_.w16(kPlayStub + 2u * i, stub[i]);
    }
    // Системные переменные TOS, которые читают драйверы.
    cpu_.w32(kTosPhystop, ram_bytes);
    cpu_.w32(kTosVbasAd, kScreen);
    cpu_.w32(kTosSysbase, kRom);
    std::memcpy(ram_, kRomHead, 8);
    // Cookie jar и переменные - как у TOS psgplay: машина STe, звук PSG и
    // DMA 8 бит. По ним драйверы выбирают ветку.
    static constexpr uint32_t kJar[][2] = {
        {fourcc("_CPU"), 0}, {fourcc("_VDO"), 0x10000}, {fourcc("_MCH"), 0x10000}, {fourcc("_SWI"), 0xff}, {fourcc("_SND"), 3}, {fourcc("_FPU"), 0}, {0, 16}};
    for (uint32_t i = 0; i < std::size(kJar); ++i) {
        cpu_.w32(kCookies + 8u * i, kJar[i][0]);
        cpu_.w32(kCookies + 8u * i + 4u, kJar[i][1]);
    }
    cpu_.w32(kTosPCookies, kCookies);
    cpu_.w32(kTosMembot, kLoad + size + 1024u);
    cpu_.w16(kTosNvbls, 4);
    cpu_.w32(kTosVblQueue, kVblQueue);
    cpu_.sr   = 0x2700; // INIT - без прерываний
    cpu_.a[7] = kSsp;
    cpu_.osp  = kUsp;
    for (uint32_t i = 0; i < 4; ++i) {
        timer_[i].channel = kTimerChannel[i];
    }
    heap_     = (kLoad + size + 0x100u + 0xffu) & ~0xffu;
    vbl_next_ = kVblCycles;
    hz_next_  = kHzCycles;
}

// INIT подпесни (D0 - её номер) с ограничением по времени.
SOUNDSINTH_COLD bool Sndh::run_init(util::ServiceFn service, void* user) {
    cpu_.d[0] = sub_;
    if (!call(kLoad, kCpuHz * kInitSecs, service, user)) return false;
    base_  += cpu_.t;
    cpu_.t  = 0;
    return true;
}

// Источник и период PLAY, длина подпесни в периодах.
SOUNDSINTH_COLD void Sndh::setup_play() {
    // PLAY - из прерывания: таймер тега или VBL; в простое маска 2.
    if (play_on_ < 4) {
        play_timer(play_on_, rate_);
    } else {
        period_ = kVblCycles;
        rate_   = (kCpuHz + kVblCycles / 2u) / kVblCycles;
    }
    cpu_.sr          = 0x2200;
    const uint32_t i = sub_ - 1u < 32u ? sub_ - 1u : 0u;
    if (frames_[i] != 0 && frames_[i] <= kMaxSecs * rate_) {
        periods_ = frames_[i];
    } else {
        periods_ = (time_s_[i] != 0 ? time_s_[i] : kDefaultSecs) * rate_;
    }
}

SOUNDSINTH_COLD bool Sndh::call(uint32_t addr, uint32_t budget, util::ServiceFn service, void* user) {
    cpu_.call(addr);
    const uint32_t end = cpu_.t + budget;
    uint32_t served    = cpu_.t;
    while (cpu_.pc != kStop && cpu_.t < end && !cpu_.dead) {
        uint32_t nx = next_event();
        if (nx > end) nx = end;
        if (nx <= cpu_.t) nx = cpu_.t + 1u;
        // Короткими кусками: вернувшийся INIT виден сразу, а не в конце куска.
        if (nx > cpu_.t + 4096u) nx = cpu_.t + 4096u;
        cpu_.run(nx);
        events();
        if (service != nullptr && cpu_.t - served >= kServiceCycles) {
            service(user);
            served = cpu_.t;
        }
    }
    return cpu_.pc == kStop && !cpu_.dead;
}

// Таймер PLAY с частотой hz: предделитель, счёт и делитель прерываний - с
// наименьшей ошибкой частоты, при равенстве - меньший делитель (как у
// psgplay).
SOUNDSINTH_COLD void Sndh::play_timer(uint32_t which, uint32_t hz) {
    uint64_t best = ~0ull;
    uint32_t ctrl = 1, count = 1;
    for (uint32_t div = 1; div <= 8; ++div) {
        for (uint32_t i = 1; i < 8; ++i) {
            const uint64_t dv    = static_cast<uint64_t>(kPre[i]) * div;
            uint64_t c           = (kMfpHz + dv * hz / 2u) / (dv * hz);
            c                    = c < 1 ? 1 : c > 255 ? 255 : c;
            const uint64_t got   = dv * c * hz; // частота MFP, которую даёт выбор
            const uint64_t score = 10u * (got > kMfpHz ? got - kMfpHz : kMfpHz - got) + div;
            if (score >= best) continue;
            best      = score;
            ctrl      = i;
            count     = static_cast<uint32_t>(c);
            play_div_ = div;
        }
    }
    Timer& tm      = timer_[which];
    const auto bit = static_cast<uint16_t>(1u << tm.channel);
    tm.data        = static_cast<uint8_t>(count);
    tm.count       = count;
    tm.step        = 0;
    timer_ctrl(tm, static_cast<uint8_t>(ctrl));
    set_ier(static_cast<uint16_t>(ier_ | bit));
    ipr_                          = static_cast<uint16_t>(ipr_ & ~bit);
    isr_                          = static_cast<uint16_t>(isr_ & ~bit);
    imr_                          = static_cast<uint16_t>(imr_ | bit);
    const uint64_t units_per_play = static_cast<uint64_t>(kPre[ctrl]) * count * play_div_ * kCpuHz;
    period_                       = static_cast<uint32_t>((units_per_play + kMfpHz / 2u) / kMfpHz);
    rate_ = static_cast<uint32_t>((static_cast<uint64_t>(kMfpHz) + kPre[ctrl] * count * play_div_ / 2u) / (kPre[ctrl] * count * play_div_));
}

// Вход прерывания PLAY: каждое play_div_-е - в обработчик PLAY, остальные -
// сразу RTE.
void Sndh::play_gate() {
    if (play_cnt_ >= play_div_) play_cnt_ = 0;
    if (play_cnt_++ == 0) {
        cpu_.pc = kPlayStub;
        return;
    }
    eoi(play_on_);
    rte();
}

// Конец обслуживания таймера i из ПЗУ: снять его бит ISR (как psgplay после
// обработчика таймера); при VBL ничего.
void Sndh::eoi(uint32_t i) {
    if (i >= 4) return;
    isr_ = static_cast<uint16_t>(isr_ & ~(1u << kTimerChannel[i]));
    update_irq();
}

void Sndh::rte() {
    const uint16_t s   = cpu_.r16(cpu_.a[7]);
    cpu_.a[7]         += 2;
    const uint32_t to  = cpu_.pop32();
    cpu_.set_sr(s);
    cpu_.pc = to;
}

void Sndh::run_to(uint32_t until) {
    while (cpu_.t < until && !cpu_.dead) {
        uint32_t nx = next_event();
        if (nx > until) nx = until;
        if (nx <= cpu_.t) nx = cpu_.t + 1u;
        cpu_.run(nx);
        events();
    }
}

uint32_t Sndh::period_samples() const {
    return chiptune::period_samples(base_, period_, kCpuHz);
}

void Sndh::frame(const CmdSink& sink) {
    sink_    = &sink;
    dma_lim_ = period_samples();
    s0_      = base_ * kLogRate / kCpuHz;
    dma_f0_  = static_cast<uint32_t>(base_ * kLogRate * 32u / kCpuHz - base_ * kLogRate / kCpuHz * 32u);
    if (!primed_) {
        primed_ = true;
        for (uint32_t r = 0; r < 14; ++r) {
            const uint8_t b[3] = {kCmdAy, static_cast<uint8_t>(r), static_cast<uint8_t>(ym_[r] & chips::AyChip::reg_mask(r))};
            sink.write(sink.self, 0, b, 3);
        }
        // DMA, начатый в INIT: его уровень и громкость.
        microwire_logged();
        if (dma_out_[0] != 0 || dma_out_[1] != 0) log_dma_sample(dma_out_[0], dma_out_[1], base_ << 16);
    }
    run_to(period_);
    base_  += period_;
    cpu_.t  = cpu_.t > period_ ? cpu_.t - period_ : 0u;
}

// ym_ - байт целиком, как записан: YM2149, в отличие от AY-3-8910, читается
// обратно без маски (драйвер The Toyottes ждёт в цикле, пока прочитанное не
// совпадёт с записанным; psgplay - так же). В журнал - значение с маской.
void Sndh::emit(uint8_t reg, uint8_t raw) {
    if (reg >= chips::kAySoundRegs) {
        ym_[reg & 15u] = raw;
        return;
    }
    const auto v    = static_cast<uint8_t>(raw & chips::AyChip::reg_mask(reg));
    const bool same = (ym_[reg] & chips::AyChip::reg_mask(reg)) == v;
    ym_[reg]        = raw;
    if (primed_ && reg != chips::kAyRegEnvShape && same) return;
    if (!primed_ || sink_ == nullptr) return;
    dma_run(); // отсчёты DMA до этой записи - раньше неё в журнале
    const uint64_t now = base_ + cpu_.t;
    const uint32_t at  = sample_in_period(now, kCpuHz, s0_, dma_lim_);
    if (vgm::fmt::ay_level_reg(reg)) {
        // Фаза записи в 1/32 отсчёта: SID-голоса и digi держатся на времени.
        const uint8_t b[4] = {vgm::fmt::kCmdAyPhase, reg, v, static_cast<uint8_t>(now * vgm::fmt::kLogRate % kCpuHz * 32u / kCpuHz)};
        sink_->write(sink_->self, at, b, 4);
        return;
    }
    const uint8_t b[3] = {kCmdAy, reg, v};
    sink_->write(sink_->self, at, b, 3);
}

// ---- MFP ----

void Sndh::timer_ctrl(Timer& tm, uint8_t ctrl) {
    timers_due();
    if (tm.step != 0) tm.count = timer_count(tm) != 0 ? timer_count(tm) : 256u;
    tm.ctrl          = ctrl;
    const uint32_t m = ctrl & 0x0fu;
    if (m >= 1 && m <= 15 && m != 8) {
        tm.step = static_cast<uint64_t>(kPre[m & 7u]) * kCpuHz; // 9-15: ширина импульса, счёт - как задержка
    } else if (m == 8 && &tm == &timer_[1]) {
        tm.step = 512ull * kMfpHz; // счёт событий B - строки, 512 тактов
    } else {
        tm.step = 0;
    }
    if (tm.step != 0) tm.next = units() + tm.count * tm.step;
}

uint8_t Sndh::timer_count(const Timer& tm) const {
    if (tm.step == 0) return static_cast<uint8_t>(tm.count);
    // У таймера без прерывания срабатывания не отмечаются: место в круге -
    // остатком от деления.
    const uint64_t now    = units();
    const uint64_t period = tm.reload() * tm.step;
    const uint64_t left   = tm.next > now ? tm.next - now : period - (now - tm.next) % period;
    return static_cast<uint8_t>((left + tm.step - 1u) / tm.step);
}

// Срабатывание после now (next <= now): события ставятся ровно на
// срабатывание, и опоздание почти всегда меньше периода - без 64-битного
// деления.
namespace {
uint64_t next_fire(uint64_t next, uint64_t now, uint64_t period) {
    const uint64_t late = now - next;
    return next + (late < period ? period : (late / period + 1u) * period);
}
} // namespace

void Sndh::timer_fire(Timer& tm) {
    const uint64_t period = tm.reload() * tm.step;
    const uint64_t now    = units();
    if (tm.next <= now) tm.next = next_fire(tm.next, now, period);
    const uint16_t bit = static_cast<uint16_t>(1u << tm.channel);
    if ((ier_ & bit) != 0) ipr_ = static_cast<uint16_t>(ipr_ | bit);
}

// Срабатывания, наступившие до записи в регистр посреди команды, - по
// прежней настройке: на MFP прерывание к этому такту уже ждёт.
void Sndh::timers_due() {
    const uint64_t now = units();
    for (Timer& tm : timer_) {
        if (tm.step != 0 && tm.next <= now) timer_fire(tm);
    }
}

// IER: срабатывания при выключенном прерывании теряются - включённый
// таймер сперва молча догоняет время, иначе просроченное срабатывание дало
// бы ложное прерывание.
void Sndh::set_ier(uint16_t ier) {
    timers_due();
    const uint64_t now = units();
    for (Timer& tm : timer_) {
        const uint32_t bit = 1u << tm.channel;
        if (tm.step == 0 || (ier_ & bit) != 0 || (ier & bit) == 0 || tm.next > now) continue;
        const uint64_t period = tm.reload() * tm.step;
        tm.next               = next_fire(tm.next, now, period);
    }
    ier_  = ier;
    ipr_ &= ier_;
}

void Sndh::update_irq() {
    const uint16_t pend = static_cast<uint16_t>(ipr_ & imr_);
    bool mfp            = false;
    if (pend != 0) {
        mfp = (vr_ & kVrSoftEoi) == 0 || (isr_ >> top_bit(pend)) == 0;
    }
    cpu_.irq(mfp ? kIplMfp : vbl_pending_ ? kIplVbl : 0u);
}

uint32_t Sndh::ack(void* self, uint32_t level) {
    auto* me = static_cast<Sndh*>(self);
    if (level == kIplVbl) {
        me->vbl_pending_ = false;
        me->update_irq();
        return 0;
    }
    const uint16_t pend = static_cast<uint16_t>(me->ipr_ & me->imr_);
    if (pend == 0) {
        me->update_irq();
        return 24u; // запроса нет: ложное прерывание, как у psgplay (CF68901_INT_ACK_SPURIOUS)
    }
    const uint32_t ch = top_bit(pend);
    const auto bit    = static_cast<uint16_t>(1u << ch);
    me->ipr_          = static_cast<uint16_t>(me->ipr_ & ~bit);
    if ((me->vr_ & kVrSoftEoi) != 0) me->isr_ = static_cast<uint16_t>(me->isr_ | bit);
    me->update_irq();
    return (me->vr_ & 0xf0u) | ch;
}

uint32_t Sndh::next_event() const {
    uint64_t nx = vbl_next_ < hz_next_ ? vbl_next_ : hz_next_;
    // Только таймеры с разрешённым прерыванием: таймер на сотни килогерц без
    // него (скорость порта) иначе дробил бы исполнение на каждом срабатывании.
    for (const Timer& tm : timer_) {
        if (tm.step == 0 || (ier_ >> tm.channel & 1u) == 0) continue;
        const uint64_t c = (tm.next + kMfpHz - 1u) / kMfpHz;
        if (c < nx) nx = c;
    }
    const uint64_t d = dma_deadline();
    if (d < nx) nx = d;
    return nx > base_ ? static_cast<uint32_t>(nx - base_ < 0xffffffffu ? nx - base_ : 0xffffffffu) : 0u;
}

void Sndh::events() {
    dma_run();
    const uint64_t now = base_ + cpu_.t;
    const uint64_t u   = units();
    for (Timer& tm : timer_) {
        if (tm.step != 0 && tm.next <= u) timer_fire(tm);
    }
    if (now >= vbl_next_) {
        vbl_pending_  = true;
        vbl_next_    += kVblCycles;
        cpu_.w32(kTosFrclock, cpu_.r32(kTosFrclock) + 1u);
    }
    while (now >= hz_next_) {
        hz_next_ += kHzCycles;
        cpu_.w32(kTosHz200, cpu_.r32(kTosHz200) + 1u);
        if ((++hz_ticks_ & 3u) == 0) dosound_tick(); // TOS: звук на каждом четвёртом тике таймера C
    }
    update_irq();
}

// ---- Регистры машины ----

uint8_t Sndh::read8(void* self, uint32_t addr) {
    auto* me = static_cast<Sndh*>(self);
    if (addr >= kYmBase && addr < kYmEnd) {
        if ((addr & 1u) != 0) return 0xff;
        return me->sel_ < 16 ? me->ym_[me->sel_] : 0xff;
    }
    if (addr >= kMfpBase && addr < kMfpEnd) {
        if ((addr & 1u) == 0) return 0xff;
        const uint32_t r = (addr - kMfpFirst) / 2u;
        switch (r) {
            case kGpip: // GPIP7 - монитор цветной, в нуле - кадр DMA играет
                return static_cast<uint8_t>((me->gpip_ & 0x7fu) | (me->dma_on_ ? 0u : 0x80u));
            case kAer:
                return me->aer_;
            case kDdr:
                return me->ddr_;
            case kIera:
                return static_cast<uint8_t>(me->ier_ >> 8);
            case kIerb:
                return static_cast<uint8_t>(me->ier_);
            case kIpra:
                return static_cast<uint8_t>(me->ipr_ >> 8);
            case kIprb:
                return static_cast<uint8_t>(me->ipr_);
            case kIsra:
                return static_cast<uint8_t>(me->isr_ >> 8);
            case kIsrb:
                return static_cast<uint8_t>(me->isr_);
            case kImra:
                return static_cast<uint8_t>(me->imr_ >> 8);
            case kImrb:
                return static_cast<uint8_t>(me->imr_);
            case kVr:
                return me->vr_;
            case kTacr:
                return me->timer_[0].ctrl;
            case kTbcr:
                return me->timer_[1].ctrl;
            case kTcdcr:
                return static_cast<uint8_t>(me->timer_[2].ctrl << 4 | me->timer_[3].ctrl);
            case kTadr:
            case kTbdr:
            case kTcdr:
            case kTddr:
                return me->timer_count(me->timer_[r - kTadr]);
            case kTsr:
                return 0x80; // TSR: буфер передачи пуст
            default:
                return 0;
        }
    }
    if (addr >= kMwData && addr < kMwEnd) {
        // Передача: данные и маска повёрнуты на 1 + прошедшие такты 1 МГц,
        // 15 тактов; драйвер ждёт начала и конца сдвига по маске.
        const uint32_t sh = me->mw_shift();
        uint16_t v        = addr < kMwMask ? me->mw_data_ : me->mw_mask_;
        if (sh != 0) v = static_cast<uint16_t>(v << sh | v >> (16u - sh));
        return static_cast<uint8_t>(v >> ((addr & 1u) != 0 ? 0 : 8));
    }
    if (addr >= kDmaBase && addr < kMwData) return (addr & 1u) != 0 ? me->dma_read((addr - kDmaBase) >> 1) : 0;
    if (addr == kAciaKbd) return 0x02; // ACIA клавиатуры: передача готова
    // PAL, свободные разряды - 1, как у Hatari: драйверы Mad Max, Jas Brooke
    // на 60 Гц пропускают каждый шестой вызов PLAY.
    if (addr == kSyncMode) return 0xfe;
    if (addr >= kVideoBase && addr < kVideoEnd) return 0;
    if (addr >= kRom && addr < kRom + sizeof(kRomHead)) return kRomHead[addr - kRom];
    // Остальное ПЗУ - RTE: вектор, прочитанный драйвером как данные, тот
    // же, что у psgplay, а переход по нему возвращает из прерывания.
    if (addr >= kRom && addr < kRom + 0x40000u) return (addr & 1u) != 0 ? 0x73 : 0x4e;
    return 0xff;
}

void Sndh::write8(void* self, uint32_t addr, uint8_t v) {
    auto* me = static_cast<Sndh*>(self);
    if (addr >= kYmBase && addr < kYmEnd) {
        // Байт 68000 идёт на обе половины шины: YM слышит и нечётный адрес.
        me->ym_write(addr, v);
        return;
    }
    if (addr >= kMfpBase && addr < kMfpEnd) {
        if ((addr & 1u) == 0) return;
        const uint32_t r = (addr - kMfpFirst) / 2u;
        switch (r) {
            case kGpip:
                me->gpip_ = v;
                break;
            case kAer:
                me->aer_ = v;
                break;
            case kDdr:
                me->ddr_ = v;
                break;
            case kIera:
                me->set_ier(static_cast<uint16_t>((me->ier_ & 0x00ffu) | v << 8));
                break;
            case kIerb:
                me->set_ier(static_cast<uint16_t>((me->ier_ & 0xff00u) | v));
                break;
            case kIpra:
                me->ipr_ = static_cast<uint16_t>(me->ipr_ & (v << 8 | 0x00ffu));
                break;
            case kIprb:
                me->ipr_ = static_cast<uint16_t>(me->ipr_ & (0xff00u | v));
                break;
            case kIsra:
                me->isr_ = static_cast<uint16_t>(me->isr_ & (v << 8 | 0x00ffu));
                break;
            case kIsrb:
                me->isr_ = static_cast<uint16_t>(me->isr_ & (0xff00u | v));
                break;
            case kImra:
                me->imr_ = static_cast<uint16_t>((me->imr_ & 0x00ffu) | v << 8);
                break;
            case kImrb:
                me->imr_ = static_cast<uint16_t>((me->imr_ & 0xff00u) | v);
                break;
            case kVr:
                me->vr_ = v;
                if ((v & kVrSoftEoi) == 0) me->isr_ = 0;
                break;
            case kTacr:
                me->timer_ctrl(me->timer_[0], v & 0x0fu);
                break;
            case kTbcr:
                me->timer_ctrl(me->timer_[1], v & 0x0fu);
                break;
            case kTcdcr:
                me->timer_ctrl(me->timer_[2], (v >> 4) & 7u);
                me->timer_ctrl(me->timer_[3], v & 7u);
                break;
            case kTadr:
            case kTbdr:
            case kTcdr:
            case kTddr: {
                me->timers_due();
                Timer& tm = me->timer_[r - kTadr];
                tm.data   = v;
                if (tm.step == 0) tm.count = v != 0 ? v : 256u;
                break;
            }
            default:
                break;
        }
        // Таймер или его прерывание сменились: следующее событие - заново.
        if (r == kIera || r == kIerb || (r >= kTacr && r <= kTddr)) me->cpu_.yield = true;
        me->update_irq();
        return;
    }
    if (addr >= kMwData && addr < kMwEnd) {
        if (me->mw_shift() != 0) return; // во время передачи запись не принимается
        uint16_t& r = addr < kMwMask ? me->mw_data_ : me->mw_mask_;
        r           = (addr & 1u) != 0 ? static_cast<uint16_t>((r & 0xff00u) | v) : static_cast<uint16_t>((r & 0x00ffu) | v << 8);
        if (addr == kMwDataLow) {
            me->mw_at_ = me->mw_now();
            me->microwire();
        }
        return;
    }
    if (addr >= kDmaBase && addr < kMwData && (addr & 1u) != 0) me->dma_write((addr - kDmaBase) >> 1, v);
}

// YM на старшей половине шины: 0 - выбор, 2 - данные, с зеркалами.
void Sndh::ym_write(uint32_t addr, uint8_t v) {
    if ((addr & 2u) == 0) {
        sel_ = v;
    } else if (sel_ < 16) {
        emit(sel_, v);
    }
}

// Слово: YM получает старший байт, остальное - побайтно.
void Sndh::write16(void* self, uint32_t addr, uint16_t v) {
    auto* me = static_cast<Sndh*>(self);
    if (addr >= kYmBase && addr < kYmEnd) {
        me->ym_write(addr, static_cast<uint8_t>(v >> 8));
        return;
    }
    write8(self, addr, static_cast<uint8_t>(v >> 8));
    write8(self, addr + 1u, static_cast<uint8_t>(v));
}

// Сценарий Dosound, как soundirq TOS (EmuTOS bios/sound.c, sndirq):
// 0x00-0x7F рег, значение (YM выше 15 не отвечает); 0x80 x - рабочий байт;
// 0x81 рег, шаг, предел - шаг к рабочему байту, запись, до предела по тику;
// 0x82-0xFF n - пропустить n тиков (0 - конец).
void Sndh::dosound_tick() {
    if (ds_ptr_ == 0) return;
    if (ds_wait_ != 0) {
        --ds_wait_;
        return;
    }
    for (uint32_t guard = 0; guard < 256 && ds_ptr_ != 0; ++guard) {
        const uint8_t cmd = cpu_.r8(ds_ptr_);
        if (cmd < 0x80) {
            ds_write(cmd, cpu_.r8(ds_ptr_ + 1u));
            ds_ptr_ += 2;
        } else if (cmd == 0x80) {
            ds_temp_  = cpu_.r8(ds_ptr_ + 1u);
            ds_ptr_  += 2;
        } else if (cmd == 0x81) {
            const uint8_t reg = cpu_.r8(ds_ptr_ + 1u);
            const auto inc    = static_cast<int8_t>(cpu_.r8(ds_ptr_ + 2u));
            const uint8_t end = cpu_.r8(ds_ptr_ + 3u);
            ds_temp_          = static_cast<uint8_t>(ds_temp_ + inc);
            ds_write(reg, ds_temp_);
            if (ds_temp_ == end) ds_ptr_ += 4;
            return;
        } else {
            const uint8_t n = cpu_.r8(ds_ptr_ + 1u);
            ds_ptr_         = n == 0 ? 0u : ds_ptr_ + 2u;
            ds_wait_        = n;
            return;
        }
    }
}

// Запись Dosound: регистр 7 сохраняет разряды портов 6-7, как у TOS.
void Sndh::ds_write(uint8_t reg, uint8_t v) {
    if (reg >= 16) return;
    emit(reg, reg == 7 ? static_cast<uint8_t>((ym_[7] & 0xc0u) | (v & 0x3fu)) : v);
}

// ---- Звук DMA STE ----

void Sndh::dma_watch(void* self) {
    static_cast<Sndh*>(self)->dma_run();
}

// Отсчёты DMA, наступившие к текущему такту.
SOUNDSINTH_NOINLINE void Sndh::dma_run() {
    const uint64_t now = (base_ + cpu_.t) << 16;
    while (dma_next_ <= now && ((dma_regs_[kDmaCtrl] & kDmaCtrlPlay) != 0 || dma_fifo_n_ != 0)) {
        dma_tick();
    }
}

// Отсчёт: FIFO дополняется парами байтов, пока есть место и кадр не
// кончился (конец - остановка, при повторе - старт с записанных
// регистров); затем из FIFO - байт моно или пара стерео. Пустой FIFO -
// прежний отсчёт.
void Sndh::dma_tick() {
    while ((dma_regs_[kDmaCtrl] & kDmaCtrlPlay) != 0 && dma_fifo_n_ <= 6 && dma_counter_ != dma_end_) {
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t a                               = dma_counter_++ & kDmaMask;
            dma_fifo_[(dma_fifo_at_ + dma_fifo_n_++) & 7u] = static_cast<int8_t>(a < cpu_.ram_bytes ? ram_[a] : 0u);
        }
        dma_counter_ &= kDmaMask;
        if (dma_counter_ == dma_end_) {
            const bool repeat = (dma_regs_[kDmaCtrl] & kDmaCtrlRepeat) != 0;
            dma_stop();
            if (repeat) {
                dma_hold_[0] |= 1u;
                dma_start();
            }
        }
    }
    if (dma_fifo_n_ != 0) {
        auto pop = [this]() {
            const int8_t s = dma_fifo_[dma_fifo_at_];
            dma_fifo_at_   = static_cast<uint8_t>((dma_fifo_at_ + 1u) & 7u);
            --dma_fifo_n_;
            return s;
        };
        dma_out_[0] = pop();
        dma_out_[1] = (dma_regs_[kDmaMode] & kDmaModeMono) != 0 ? dma_out_[0] : dma_fifo_n_ != 0 ? pop() : dma_out_[0];
    }
    const uint64_t at  = dma_next_;
    dma_next_         += kDmaStep[dma_regs_[kDmaMode] & kDmaModeRate];
    if (dma_out_[0] != dma_logged_[0] || dma_out_[1] != dma_logged_[1]) log_dma_sample(dma_out_[0], dma_out_[1], at);
}

void Sndh::dma_start() {
    std::memcpy(dma_regs_, dma_hold_, sizeof(dma_regs_));
    dma_base_    = static_cast<uint32_t>(dma_regs_[kDmaStartHi] << 16 | dma_regs_[kDmaStartHi + 1] << 8 | dma_regs_[kDmaStartHi + 2]);
    dma_counter_ = dma_base_;
    dma_end_     = static_cast<uint32_t>(dma_regs_[kDmaEndHi] << 16 | dma_regs_[kDmaEndHi + 1] << 8 | dma_regs_[kDmaEndHi + 2]);
    // Запись машины в кадр - после чтения DMA до её такта (как у psgplay).
    cpu_.watch_from = dma_base_;
    cpu_.watch_span = (dma_end_ - dma_base_) & kDmaMask;
    dma_active(true);
}

void Sndh::dma_stop() {
    dma_hold_[0] &= 2u;
    std::memcpy(dma_regs_, dma_hold_, sizeof(dma_regs_));
    dma_base_ = dma_counter_ = dma_end_ = 0;
    cpu_.watch_from = cpu_.watch_span = 0;
    dma_active(false);
}

// Сигнал "кадр играет": TAI - счёт событий таймера A по фронту, который
// выбирает AER (разряд 4); GPIP7 - инверсия сигнала, прерывание канала 15
// по фронту AER (разряд 7).
void Sndh::dma_active(bool on) {
    if (on == dma_on_) return;
    dma_on_  = on;
    Timer& a = timer_[0];
    if (a.ctrl == 8 && on == ((aer_ & 0x10u) != 0) && --a.count == 0) {
        a.count = a.data != 0 ? a.data : 256u;
        if ((ier_ & kMfpIntTimerA) != 0) ipr_ = static_cast<uint16_t>(ipr_ | kMfpIntTimerA);
    }
    if ((ddr_ & 0x80u) == 0 && !on == ((aer_ & 0x80u) != 0) && (ier_ & kMfpIntGpip7) != 0) ipr_ = static_cast<uint16_t>(ipr_ | kMfpIntGpip7);
}

// Такт (от начала, не Q16), раньше которого кадр не кончится: до конца
// осталось left байт, FIFO забирает вперёд не больше своего свободного места.
// Без прерывания по концу кадра - никогда.
uint64_t Sndh::dma_deadline() const {
    if ((dma_regs_[kDmaCtrl] & kDmaCtrlPlay) == 0 || ((ier_ & kMfpIntGpip7) == 0 && (timer_[0].ctrl != 8 || (ier_ & kMfpIntTimerA) == 0))) return ~0ull;
    const uint32_t left  = (dma_end_ - dma_counter_) & kDmaMask;
    const uint32_t slack = 8u - dma_fifo_n_;
    const uint32_t per   = (dma_regs_[kDmaMode] & kDmaModeMono) != 0 ? 1u : 2u;
    const uint32_t ticks = left > slack + per ? (left - slack) / per - 1u : 0u;
    return (dma_next_ + ticks * kDmaStep[dma_regs_[kDmaMode] & kDmaModeRate] + 0xffffu) >> 16;
}

uint8_t Sndh::dma_read(uint32_t reg) {
    dma_run();
    update_irq();
    ++dma_touch_;
    if (reg >= 4 && reg <= 6) return static_cast<uint8_t>((dma_counter_ >> (8u * (6u - reg))) & (reg == 4 ? 0x3fu : reg == 6 ? 0xfeu : 0xffu));
    return reg < sizeof(dma_regs_) ? dma_regs_[reg] : 0u;
}

// Запись - в записанные регистры; в действующие - сразу, если кадр не
// играет или запись его запускает/останавливает.
void Sndh::dma_write(uint32_t reg, uint8_t v) {
    static constexpr uint8_t kMask[17] = {0x03, 0x3f, 0xff, 0xfe, 0, 0, 0, 0x3f, 0xff, 0xfe, 0, 0, 0, 0, 0, 0, 0x83};
    if (reg >= sizeof(dma_regs_)) return;
    dma_run();
    ++dma_touch_;
    dma_hold_[reg]    = static_cast<uint8_t>(v & kMask[reg]);
    const bool toggle = ((dma_hold_[kDmaCtrl] ^ dma_regs_[kDmaCtrl]) & kDmaCtrlPlay) != 0;
    if (toggle || (dma_regs_[kDmaCtrl] & kDmaCtrlPlay) == 0) dma_regs_[reg] = dma_hold_[reg];
    if (toggle) {
        if ((dma_regs_[kDmaCtrl] & kDmaCtrlPlay) != 0) {
            const uint64_t now = (base_ + cpu_.t) << 16;
            if (dma_next_ < now) dma_next_ = now;
            dma_start();
        } else {
            dma_stop();
        }
    }
    update_irq();
    cpu_.yield = true; // конец кадра сдвинулся
}

// Команда STE DMA в журнал на такт when (от начала трека, Q16): kind -
// старшие разряды второго байта; у отсчёта (kind 0) в младших - доля
// отсчёта 1/32.
SOUNDSINTH_NOINLINE void Sndh::log_ste(uint8_t kind, int8_t l, int8_t r, uint8_t psg, uint64_t when) {
    const uint64_t rel = when > (base_ << 16) ? when - (base_ << 16) : 0u;
    uint32_t at32      = static_cast<uint32_t>((rel * kDmaToOut) >> 40) + dma_f0_;
    if ((at32 >> 5) >= dma_lim_) at32 = dma_lim_ * 32u - 1u;
    const uint8_t b[5] = {kCmdSteDma, static_cast<uint8_t>(kind | (kind == 0 ? at32 & 31u : 0u)), static_cast<uint8_t>(l), static_cast<uint8_t>(r), psg};
    sink_->write(sink_->self, at32 >> 5, b, sizeof(b));
}

// Отсчёт выхода DMA слева и справа.
void Sndh::log_dma_sample(int8_t l, int8_t r, uint64_t when) {
    if (!primed_ || sink_ == nullptr) return;
    dma_logged_[0] = l;
    dma_logged_[1] = r;
    log_ste(0, l, r, 0, when);
}

// LMC1992: ослабление слева и справа (дБ) и YM в смеси.
void Sndh::log_lmc(int8_t l, int8_t r, uint64_t when) {
    log_ste(0x80, l, r, lmc_logged_[2], when);
}

int64_t Sndh::mw_now() const {
    return static_cast<int64_t>((base_ + cpu_.t) * 1000000u / kCpuHz);
}

uint32_t Sndh::mw_shift() const {
    const int64_t c = mw_now();
    return c < mw_at_ + 15 ? static_cast<uint32_t>(1 + c - mw_at_) : 0u;
}

// Команда Microwire: разряды данных под маской по порядку; адрес 2 -
// LMC1992: регистр (разряды 6-8) и данные (0-5).
void Sndh::microwire() {
    uint32_t cmd = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((mw_mask_ & (0x8000u >> i)) != 0) cmd = cmd << 1 | ((mw_data_ & (0x8000u >> i)) != 0 ? 1u : 0u);
    }
    const uint32_t reg = (cmd >> 6) & 7u;
    if ((cmd >> 9) != 2 || reg >= sizeof(lmc_)) return;
    lmc_[reg] = static_cast<uint8_t>(cmd & 0x3fu);
    microwire_logged();
}

// Ослабление слева и справа, дБ: общее (-80..0) плюс своё (-40..0); YM в
// смеси - смеситель 1 (как у psgplay).
void Sndh::microwire_logged() {
    auto att = [](uint32_t d, uint32_t top) {
        const int32_t db = 2 * static_cast<int32_t>(d) - static_cast<int32_t>(top);
        return db > 0 ? 0 : -db;
    };
    const int32_t main = att(lmc_[3] & 0x3fu, 80);
    const auto l       = static_cast<int8_t>(main + att(lmc_[5] & 0x1fu, 40));
    const auto r       = static_cast<int8_t>(main + att(lmc_[4] & 0x1fu, 40));
    const uint8_t psg  = (lmc_[0] & 3u) == 1u ? 1u : 0u;
    if (l == static_cast<int8_t>(lmc_logged_[0]) && r == static_cast<int8_t>(lmc_logged_[1]) && psg == lmc_logged_[2]) return;
    if (!primed_ || sink_ == nullptr) return;
    dma_run();
    lmc_logged_[0] = static_cast<uint8_t>(l);
    lmc_logged_[1] = static_cast<uint8_t>(r);
    lmc_logged_[2] = psg;
    log_lmc(l, r, (base_ + cpu_.t) << 16);
}

// ---- Вызовы TOS ----

void Sndh::ret_trap(uint32_t d0) {
    cpu_.d[0] = d0;
    rte();
    cpu_.t += 100; // условная цена вызова TOS: ПЗУ не исполняется, ответ готов сразу
}

uint32_t Sndh::gemdos(uint16_t fn, uint32_t args) {
    switch (fn) {
        case GemdosFn::Super:
            return cpu_.a[7] + 6u; // режим уже супервизор
        case GemdosFn::Sversion:
            return 0x1500;
        case GemdosFn::Malloc: {
            const uint32_t n = cpu_.r32(args + 2u);
            // Остаток без переполнения: n из файла может быть любым.
            const uint32_t room = cpu_.ram_bytes > heap_ + 0x10000u ? cpu_.ram_bytes - heap_ - 0x10000u : 0u;
            if (n == 0xffffffffu) return room;
            if (n > room) return 0;
            const uint32_t at = heap_;
            heap_             = (heap_ + n + 15u) & ~15u;
            return at;
        }
        default:
            return 0;
    }
}

uint32_t Sndh::bios(uint16_t fn, uint32_t args) {
    if (fn != BiosFn::Setexc) return 0;
    const uint32_t n = cpu_.r16(args + 2u) & 0xffu, vec = cpu_.r32(args + 4u);
    const uint32_t d0 = cpu_.r32(n * 4u);
    if (vec != 0xffffffffu) cpu_.w32(n * 4u, vec);
    return d0;
}

// false - вызов сам передал управление (Supexec), возврата из TRAP нет.
bool Sndh::xbios(uint16_t fn, uint32_t args, uint16_t saved, uint32_t& d0) {
    const uint32_t a1 = cpu_.r16(args + 2u);
    switch (fn) {
        case XbiosFn::Supexec: { // подпрограмма в супервизоре, её RTS - к вызвавшему
            const uint32_t func  = cpu_.r32(args + 2u);
            cpu_.a[7]           += 2;
            const uint32_t to    = cpu_.pop32();
            cpu_.set_sr(static_cast<uint16_t>(saved | cpu::M68k::kS));
            cpu_.push32(to);
            cpu_.pc = func;
            return false;
        }
        case XbiosFn::Xbtimer: { // (timer, ctrl, data, vector)
            if (a1 > 3) break;
            Timer& tm      = timer_[a1];
            const auto bit = static_cast<uint16_t>(1u << tm.channel);
            tm.data        = static_cast<uint8_t>(cpu_.r16(args + 6u));
            tm.count       = tm.reload();
            tm.step        = 0;
            cpu_.w32(((vr_ & 0xf0u) | tm.channel) * 4u, cpu_.r32(args + 8u));
            set_ier(static_cast<uint16_t>(ier_ | bit));
            imr_ = static_cast<uint16_t>(imr_ | bit);
            timer_ctrl(tm, static_cast<uint8_t>(cpu_.r16(args + 4u) & (a1 < 2 ? 0x0fu : 7u)));
            break;
        }
        case XbiosFn::Jdisint:
        case XbiosFn::Jenabint: {
            const auto bit = static_cast<uint16_t>(1u << (a1 & 15u));
            if (fn == XbiosFn::Jdisint) {
                set_ier(static_cast<uint16_t>(ier_ & ~bit));
                imr_ = static_cast<uint16_t>(imr_ & ~bit);
            } else {
                set_ier(static_cast<uint16_t>(ier_ | bit));
                imr_ = static_cast<uint16_t>(imr_ | bit);
            }
            break;
        }
        case XbiosFn::Mfpint: // (intno, vector)
            cpu_.w32(((vr_ & 0xf0u) | (a1 & 15u)) * 4u, cpu_.r32(args + 4u));
            break;
        case XbiosFn::Giaccess: { // (data, regno)
            const uint32_t reg = cpu_.r16(args + 4u);
            if ((reg & 0x80u) != 0) {
                emit(static_cast<uint8_t>(reg & 15u), static_cast<uint8_t>(a1));
                d0 = a1 & 0xffu;
            } else {
                d0 = ym_[reg & 15u];
            }
            break;
        }
        case XbiosFn::Offgibit:
            ym_[14] = static_cast<uint8_t>(ym_[14] & a1);
            break;
        case XbiosFn::Ongibit:
            ym_[14] = static_cast<uint8_t>(ym_[14] | a1);
            break;
        case XbiosFn::Physbase:
        case XbiosFn::Logbase:
            d0 = kScreen;
            break;
        case XbiosFn::Dosound: { // (сценарий): прежний адрес
            const uint32_t p = cpu_.r32(args + 2u);
            d0               = ds_ptr_;
            if ((p & 0x80000000u) == 0) {
                ds_ptr_  = p;
                ds_wait_ = 0;
            }
            break;
        }
        default:
            break;
    }
    update_irq();
    cpu_.yield = true;
    return true;
}

void Sndh::tos(void* self, uint32_t pc) {
    auto* me = static_cast<Sndh*>(self);
    // Прерывания: VBL и таймеры - вход PLAY, если это его источник; прочее ПЗУ - RTE.
    uint32_t src = pc == kVbl ? 4u : kNoSource;
    for (uint32_t i = 0; i < std::size(kTimerVec); ++i) {
        if (pc == kTimerVec[i]) src = i;
    }
    if (src != kNoSource) {
        if (src == me->play_on_) {
            me->play_gate();
        } else {
            me->eoi(src);
            me->rte();
        }
        return;
    }
    cpu::M68k& c    = me->cpu_;
    const bool bios = pc == kRte && c.r16(c.r32(c.a[7] + 2u) - 2u) == kTrap13;
    if (pc != kGemdos && pc != kXbios && !bios) {
        me->rte();
        return;
    }
    const uint16_t saved = c.r16(c.a[7]);
    // Аргументы - на стеке вызывавшего: в супервизоре над кадром, иначе на USP.
    const uint32_t args = (saved & cpu::M68k::kS) != 0 ? c.a[7] + 6u : c.osp;
    const uint16_t fn   = c.r16(args);
    uint32_t d0         = 0;
    if (pc == kGemdos) {
        d0 = me->gemdos(fn, args);
    } else if (bios) {
        d0 = me->bios(fn, args);
    } else if (!me->xbios(fn, args, saved, d0)) {
        return;
    }
    me->ret_trap(d0);
}

} // namespace soundsinth::chiptune
