// SPDX-License-Identifier: MIT
#include "core/chiptune/chiptune_track.h"

#include <cinttypes>
#include <cmath>
#include <cstring>
#include <new>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "core/chips/ay_chip.h"
#include "core/memory/arena.h"
#include "core/memory/psram_store.h"
#include "core/chiptune/asc.h"
#include "core/chiptune/ayemul.h"
#include "core/chiptune/dump.h"
#include "core/chiptune/etracker.h"
#include "core/chiptune/pt2.h"
#include "core/chiptune/pt3.h"
#include "core/chiptune/sqt.h"
#include "core/chiptune/psc.h"
#include "core/chiptune/ftc.h"
#include "core/chiptune/stc.h"
#include "core/chiptune/stp.h"
#include "core/chiptune/psm.h"
#include "core/chiptune/gtr.h"
#include "core/chiptune/kss.h"
#include "core/chiptune/sap.h"
#include "core/chiptune/sndh.h"
#include "core/chiptune/pt1.h"
#include "core/chiptune/tfe.h"
#include "core/chiptune/tfm.h"
#include "core/chiptune/unpack.h"
#include "core/vgm/vgm_track.h"

namespace soundsinth::chiptune {

namespace memory = soundsinth::memory;

namespace {

constexpr uint32_t kFadeSeconds = vgm::kFadeFrames / vgm::kRate;
constexpr uint32_t kMaxSeconds  = 30u * 60u; // 30 минут
constexpr uint32_t kLogHeader   = 0x100;
constexpr uint8_t kCmdAy        = 0xA0;
constexpr uint8_t kCmdSaa       = 0xBD;
constexpr uint8_t kCmdBeeper    = 0x32; // уровень (разряд 7) и фаза в отсчёте (0-4)
// Разряд 31 частоты бипера и DMA STE: чип показывается, только когда
// зазвучал (ChipSpec::standby).
constexpr uint32_t kStandby    = 0x80000000u;
constexpr uint8_t kCmdOpn      = 0x55; // YM2203; второй чип - 0xA5
constexpr uint8_t kCmdWait     = 0x61;
constexpr uint8_t kCmdWait60   = 0x62; // 735 отсчётов
constexpr uint8_t kCmdWait50   = 0x63; // 882 отсчёта
constexpr uint8_t kCmdEnd      = 0x66;
constexpr uint32_t kGd3Fields  = 11;
constexpr uint32_t kSaaClockHz = 8000000; // SAM Coupe
constexpr uint32_t kOpnClockHz = 3500000; // TurboSound FM
// Регистры SAA1099, которые пишет E-Tracker; 0x1C - включение звука.
constexpr uint8_t kSaaWritten[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x08, 0x09, 0x0A, 0x0B, 0x0C,
                                   0x0D, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x18, 0x19, 0x1C};

// Подвал пары 02TS: метки с '!', длины модулей; подвал сразу за вторым
// модулем. false - подвала нет.
bool ts_footer(const uint8_t* tail, uint32_t size, uint32_t& s1, uint32_t& s2) {
    if (size < kTailBytes || std::memcmp(tail + 12, "02TS", 4) != 0) return false;
    auto id = [](const uint8_t* p) { return p[0] < 0x80 && p[1] < 0x80 && p[2] < 0x80 && p[3] == '!'; };
    if (!id(tail) || !id(tail + 6) || tail[5] > 0x7F || tail[11] > 0x7F) return false;
    s1                = static_cast<uint32_t>(tail[4] | tail[5] << 8);
    s2                = static_cast<uint32_t>(tail[10] | tail[11] << 8);
    const uint32_t at = size - kTailBytes;
    return at == s1 + s2 && at >= 256u && at <= 65534u;
}

// Пара TurboSound двумя файлами TR-DOS (X1 и X2 подряд, Ugly Player отдаёт
// X1 до конца X2): второй модуль PT3 с границы сектора, у половин одно
// непустое название, число позиций и петля. false - второго модуля нет.
bool ts_split(const uint8_t* file, uint32_t size, uint32_t& s1) {
    constexpr uint32_t kTitle = 0x1E, kTitleBytes = 32, kPositions = 0x65, kPositionList = 0xC9;
    for (uint32_t at = 256; at + kPositionList < size; at += 256) {
        const uint8_t* b = file + at;
        if (std::memcmp(b, "ProTracker 3.", 13) != 0 && std::memcmp(b, "Vortex Tracker II", 17) != 0) continue;
        bool blank = true;
        for (uint32_t i = 0; i < kTitleBytes; ++i) {
            if (file[kTitle + i] > ' ') blank = false;
        }
        if (blank || std::memcmp(b + kTitle, file + kTitle, kTitleBytes) != 0 || std::memcmp(b + kPositions, file + kPositions, 2) != 0) return false;
        s1 = at;
        return true;
    }
    return false;
}

// Журнал или только его длина (out == nullptr).
struct Writer {
    uint8_t* out = nullptr;
    uint32_t at  = 0;
    uint32_t cap = 0; // за cap не пишется, at растёт дальше: переполнение видно
    void put(uint8_t b) {
        if (at < cap) out[at] = b;
        ++at;
    }
    void put3(uint8_t a, uint8_t b, uint8_t c) {
        put(a);
        put(b);
        put(c);
    }
    // Пауза n отсчётов 44100 Гц.
    void wait(uint32_t n) {
        if (n == 882) {
            put(kCmdWait50);
        } else if (n == 735) {
            put(kCmdWait60);
        } else if (n != 0) {
            put3(kCmdWait, static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8));
        }
    }
    void le32(uint32_t pos, uint32_t v) {
        for (uint32_t i = 0; i < 4; ++i) {
            out[pos + i] = static_cast<uint8_t>(v >> (8 * i));
        }
    }
};

// Проигрыватели модуля, живут в сценарии AyModule. .ay, KSS и SAP здесь
// только открываются для пробного прогона, SNDH только опознаётся.
struct Modules {
    enum class Kind : uint8_t { Pt3, Pt3Pair, Pt2, Stc, Asc, Stp, Psm, Gtr, Pt1, Sqt, Psc, Ftc, ETracker, Tfd, Tfc, Tfe, Dump, AyEmul, Kss, Sap, Sndh };
    Kind kind = Kind::Pt3;
    Pt3 pt3[2];
    Pt2 pt2;
    Stc stc;
    Asc asc;
    Stp stp;
    Psm psm;
    Gtr gtr;
    Pt1 pt1;
    Sqt sqt;
    Psc psc;
    Ftc ftc;
    ETracker etr;
    Tfd tfd;
    Tfc tfc;
    Tfe tfe;
    Dump dump;
    AyEmul ayemul;
    Kss kss;
    Sap sap;
    uint8_t prev[2][kSaaRegs] = {};      // записанное в журнал - для записи изменений
    uint8_t* image            = nullptr; // Stc::kImageMax байт под образ ST1/ST3, nullptr - не открывать их
    // Буфер из временного PSRAM: у TF0/TFE заголовок и используемые
    // паттерны, у записей регистров распакованное; psram == nullptr - TF0,
    // TFE и записи с распаковкой не открывать.
    memory::PsramStore* psram = nullptr;
    uint8_t* big              = nullptr;
    uint32_t big_cap          = 0;
    // Обслуживание шины на время прогонов Z80 при открытии: подбор песни KSS,
    // пробный прогон .ay и KSS.
    void (*service)(void*) = nullptr;
    void* user             = nullptr;

    // Длина и петля - по первому модулю, как у ZXTune.
    uint32_t loops() const {
        switch (kind) {
            case Kind::ETracker:
                return etr.loops();
            case Kind::Tfd:
                return tfd.loops();
            case Kind::Tfc:
                return tfc.loops();
            case Kind::Tfe:
                return tfe.loops();
            case Kind::Dump:
                return dump.loops();
            case Kind::Pt2:
                return pt2.loops();
            case Kind::Stc:
                return stc.loops();
            case Kind::Asc:
                return asc.loops();
            case Kind::Stp:
                return stp.loops();
            case Kind::Psm:
                return psm.loops();
            case Kind::Gtr:
                return gtr.loops();
            case Kind::Pt1:
                return pt1.loops();
            case Kind::Sqt:
                return sqt.loops();
            case Kind::Psc:
                return psc.loops();
            case Kind::Ftc:
                return ftc.loops();
            default:
                return pt3[0].loops();
        }
    }
    uint32_t rate() const { return kind == Kind::Tfc ? tfc.rate() : kind == Kind::Dump ? dump.rate() : 50u; }

    // Кадр модуля в журнал. В журнал - изменившиеся регистры (в первом
    // кадре все). R13 AY - когда кадр его пишет (запись перезапускает
    // огибающую); огибающие SAA - каждый кадр, как исходный проигрыватель
    // E-Tracker; записи YM2203 - все и по порядку, как в потоке.
    void frame(Writer& w, bool first) {
        switch (kind) {
            case Kind::ETracker: {
                SaaRegs sa;
                etr.frame(sa);
                for (const uint8_t r : kSaaWritten) {
                    const uint8_t v = sa.r[r];
                    if (!(r == 0x18 || r == 0x19 || first || v != prev[0][r])) continue;
                    w.put3(kCmdSaa, r, v);
                    prev[0][r] = v;
                }
                return;
            }
            case Kind::Tfd:
            case Kind::Tfc:
            case Kind::Tfe: {
                const TfmSink sink{&w, [](void* self, uint32_t chip, uint8_t reg, uint8_t val) {
                                       static_cast<Writer*>(self)->put3(chip != 0 ? kCmdOpn + 0x50u : kCmdOpn, reg, val);
                                   }};
                if (kind == Kind::Tfd) {
                    tfd.frame(sink);
                } else if (kind == Kind::Tfc) {
                    tfc.frame(sink);
                } else {
                    tfe.frame(sink);
                }
                return;
            }
            default: {
                ChipRegs ay[2];
                if (kind == Kind::Pt3) {
                    pt3[0].frame(ay);
                } else if (kind == Kind::Pt2) {
                    pt2.frame(ay[0]);
                } else if (kind == Kind::Stc) {
                    stc.frame(ay[0]);
                } else if (kind == Kind::Asc) {
                    asc.frame(ay[0]);
                } else if (kind == Kind::Stp) {
                    stp.frame(ay[0]);
                } else if (kind == Kind::Psm) {
                    psm.frame(ay[0]);
                } else if (kind == Kind::Gtr) {
                    gtr.frame(ay[0]);
                } else if (kind == Kind::Pt1) {
                    pt1.frame(ay[0]);
                } else if (kind == Kind::Sqt) {
                    sqt.frame(ay[0]);
                } else if (kind == Kind::Psc) {
                    psc.frame(ay[0]);
                } else if (kind == Kind::Ftc) {
                    ftc.frame(ay[0]);
                } else if (kind == Kind::Dump) {
                    dump.frame(ay[0]);
                } else {
                    ChipRegs r[2];
                    pt3[0].frame(r);
                    ay[0] = r[0];
                    pt3[1].frame(r);
                    ay[1] = r[0];
                }
                const uint32_t chips = kind == Kind::Pt3Pair ? 2u : kind == Kind::Pt3 ? pt3[0].chips() : 1u;
                for (uint32_t c = 0; c < chips; ++c) {
                    for (uint32_t r = 0; r < kRegs; ++r) {
                        const uint8_t v = ay[c].r[r];
                        if (!(r == 13 ? ay[c].env : first || v != prev[c][r])) continue;
                        w.put3(kCmdAy, static_cast<uint8_t>(r | (c != 0 ? 0x80u : 0u)), v);
                        prev[c][r] = v;
                    }
                }
                return;
            }
        }
    }
};

// Буфер растёт по нужде и переживает renew: второй проход открывает модуль
// в нём же. false - места нет.
bool grow(Modules& m, uint32_t need) {
    if (m.big_cap >= need) return true;
    if (m.psram == nullptr) return false;
    m.big     = memory::psram_temp_new<uint8_t>(*m.psram, need);
    m.big_cap = m.big != nullptr ? need : 0u;
    return m.big != nullptr;
}

// TF0/TFE - после всех AY, как в списке плагинов ZXTune.
bool open_tfe(Modules& m, const uint8_t* file, uint32_t size) {
    if (!Tfe::sniff(file, size)) return false;
    const uint32_t need = Tfe::need(file, size);
    if (need == 0 || !grow(m, need)) return false;
    m.kind = Modules::Kind::Tfe;
    return m.tfe.open(file, size, m.big, m.big_cap);
}

// .ay: память Z80 в буфере.
bool open_ayemul(Modules& m, const uint8_t* file, uint32_t size) {
    if (!AyEmul::sniff(file, size) || !grow(m, AyEmul::kMemBytes)) return false;
    m.kind = Modules::Kind::AyEmul;
    return m.ayemul.open(file, size, m.big);
}

// KSS: память Z80 и страница записей в ПЗУ банка в буфере; песня - подбором.
bool open_kss(Modules& m, const uint8_t* file, uint32_t size) {
    if (!Kss::sniff(file, size) || !grow(m, Kss::kMemBytes)) return false;
    m.kind = Modules::Kind::Kss;
    return m.kss.open_auto(file, size, m.big, m.service, m.user);
}

// SNDH: только опознать - ОЗУ машины (от 1 МБ) берётся один раз, уже в
// постоянной памяти трека, там же исполняется INIT.
bool open_sndh(Modules& m, const uint8_t* file, uint32_t size) {
    if (!Sndh::sniff(file, size) || Sndh::ram_need(size) == 0) return false;
    m.kind = Modules::Kind::Sndh;
    return true;
}

// SAP: память 6502 в буфере; песня - DEFSONG.
bool open_sap(Modules& m, const uint8_t* file, uint32_t size) {
    if (!Sap::sniff(file, size) || !grow(m, Sap::kMemBytes)) return false;
    m.kind = Modules::Kind::Sap;
    return m.sap.open(file, size, m.big);
}

// Машина по частоте AY/YM из файла (до 0.5%: MSX и ZX - 0.9%): Atari ST 2 МГц,
// ZX 1.7734 и Пентагон 1.75, CPC 1 МГц (и 3.5468 у рипов CPC в MYM),
// MSX 1.7898; иначе - пусто.
const char* system_by_clock(uint32_t hz) {
    struct Machine {
        uint32_t hz;
        const char* name;
    };
    static constexpr Machine kMachines[] = {{2000000, "Atari ST"},    {1773400, "ZX Spectrum"}, {1750000, "Pentagon"},
                                            {1000000, "Amstrad CPC"}, {3546800, "Amstrad CPC"}, {1789773, "MSX"}};
    for (const Machine& mc : kMachines) {
        const uint32_t d = hz > mc.hz ? hz - mc.hz : mc.hz - hz;
        if (d * 200u <= mc.hz) return mc.name;
    }
    return "";
}

// Записи регистров AY: у распаковки в начале буфера таблицы -lh5-, за ними
// распакованное.
bool open_dump(Modules& m, const uint8_t* file, uint32_t size, bool mym = false) {
    if (mym ? !Dump::sniff_mym(file, size) : !Dump::sniff(file, size, size)) return false;
    constexpr uint32_t kWork = (sizeof(Lh5Work) + 7u) & ~7u;
    const uint32_t need      = Dump::need(file, size);
    if (need != 0 && !grow(m, kWork + need)) return false;
    m.kind = Modules::Kind::Dump;
    if (need == 0) return m.dump.open(file, size, nullptr, 0, nullptr);
    return m.dump.open(file, size, m.big + kWork, need, reinterpret_cast<Lh5Work*>(m.big));
}

const char* open_modules(Modules& m, const uint8_t* file, uint32_t size) {
    if (open_dump(m, file, size) || open_ayemul(m, file, size) || open_kss(m, file, size)) return nullptr;
    if (Sap::sniff(file, size)) return open_sap(m, file, size) ? nullptr : "the SAP file is damaged or of type D or S, which are not supported";
    if (Sndh::sniff(file, size)) return open_sndh(m, file, size) ? nullptr : "the SNDH file needs more than 4 MB of Atari ST memory";
    if (Tfd::sniff(file, size)) {
        m.kind = Modules::Kind::Tfd;
        return m.tfd.open(file, size) ? nullptr : "the TFD stream is damaged";
    }
    if (Tfc::sniff(file, size)) {
        m.kind = Modules::Kind::Tfc;
        return m.tfc.open(file, size) ? nullptr : "the TFC stream is damaged";
    }
    const int32_t etr = ETracker::sniff(file, size, size);
    if (etr >= 0) {
        m.kind = Modules::Kind::ETracker;
        return m.etr.open(file + etr, size - static_cast<uint32_t>(etr)) ? nullptr : "the E-Tracker module is damaged";
    }
    uint32_t s1 = size, s2 = 0;
    m.kind = size >= kTailBytes && ts_footer(file + size - kTailBytes, size, s1, s2) ? Modules::Kind::Pt3Pair : Modules::Kind::Pt3;
    if (!m.pt3[0].open(file, s1)) {
        if (m.kind == Modules::Kind::Pt3Pair) return "not a PT3 module";
        // Без подписи - в порядке списка плагинов ZXTune.
        m.kind = Modules::Kind::Pt2;
        if (m.pt2.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Stc;
        if (m.stc.open(file, size)) return nullptr;
        if (m.image != nullptr && (m.stc.open_st1(file, size, m.image) || m.stc.open_st3(file, size, m.image))) return nullptr;
        m.kind = Modules::Kind::Asc;
        if (m.asc.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Stp;
        if (m.stp.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Psm;
        if (m.psm.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Gtr;
        if (m.gtr.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Pt1;
        if (m.pt1.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Sqt;
        if (m.sqt.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Psc;
        if (m.psc.open(file, size)) return nullptr;
        m.kind = Modules::Kind::Ftc;
        if (m.ftc.open(file, size)) return nullptr;
        return open_tfe(m, file, size) ? nullptr : "not a chiptune module";
    }
    if (m.kind == Modules::Kind::Pt3) {
        if (m.pt3[0].chips() != 1 || !ts_split(file, size, s1)) return nullptr;
        if (m.pt3[1].open(file + s1, size - s1) && m.pt3[1].chips() == 1) m.kind = Modules::Kind::Pt3Pair;
        return nullptr;
    }
    if (!m.pt3[1].open(file + s1, s2)) return "the second module of the 02TS pair is not PT3";
    if (m.pt3[0].chips() != 1 || m.pt3[1].chips() != 1) return "a TurboSound module inside the 02TS pair";
    return nullptr;
}

// Свежие проигрыватели под следующую попытку; буферы и service остаются.
void renew(Modules& m) {
    uint8_t* const image            = m.image;
    memory::PsramStore* const psram = m.psram;
    uint8_t* const big              = m.big;
    const uint32_t big_cap          = m.big_cap;
    void (*const service)(void*)    = m.service;
    void* const user                = m.user;
    new (&m) Modules();
    m.image   = image;
    m.psram   = psram;
    m.big     = big;
    m.big_cap = big_cap;
    m.service = service;
    m.user    = user;
}

// Начало модуля внутри файла: первая подпись, с которой модуль открылся;
// size - не нашёлся. У PT3 подпись - текст в начале модуля, у E-Tracker
// она за 10 байтами смещений.
uint32_t find_signed(Modules& m, const uint8_t* file, uint32_t size) {
    struct Sign {
        const char* text;
        uint32_t at; // где подпись от начала модуля
    };
    static constexpr Sign kSigns[] = {{"ProTracker 3.", 0}, {"Vortex Tracker II", 0}, {"TFMcom", 0}, {"TFMD", 0}, {"ETracker", 10}, {"TFMfmtV2", 0}};
    for (uint32_t at = 0; at < size; ++at) {
        for (const Sign& s : kSigns) {
            const uint32_t n = static_cast<uint32_t>(std::strlen(s.text));
            if (at < s.at || n > size - at || std::memcmp(file + at, s.text, n) != 0) continue;
            const uint32_t start = at - s.at;
            renew(m);
            if (open_modules(m, file + start, size - start) == nullptr) return start;
        }
    }
    return size;
}

// Начало модуля внутри файла: сперва по подписи, затем модуль без подписи
// (PT2, STC, ASC и прочие) по раскладке заголовка; size - не нашёлся.
uint32_t find_any(Modules& m, const uint8_t* file, uint32_t size) {
    const uint32_t signed_at = find_signed(m, file, size);
    if (signed_at < size) return signed_at;
    // MYM без подписи - только весь файл: разбор потока до конца файла.
    renew(m);
    if (open_dump(m, file, size, true)) return 0;
    for (uint32_t at = 0; at < size; ++at) {
        const uint8_t* p = file + at;
        const uint32_t n = size - at;
        if (!Pt2::sniff(p, n) && !Stc::sniff(p, n) && !Stc::sniff_st1(p, n) && !Stc::sniff_st3(p, n) && Asc::sniff(p, n) < 0 && !Stp::sniff(p, n) &&
            !Psc::sniff(p, n) && !Ftc::sniff(p, n) && !Psm::sniff(p, n) && !Gtr::sniff(p, n) && !Pt1::sniff(p, n) && !Tfe::sniff(p, n) && !Sqt::sniff(p, n)) {
            continue;
        }
        renew(m);
        if (open_modules(m, p, n) == nullptr) return at;
    }
    return size;
}

// Модуль внутри файла: в самом файле, иначе в распакованных блоках Hrust 1,
// MicroSpace, LZS (буфер под распакованное - из временной PSRAM). На выходе
// file и len - модуль, at - где в файле подпись или блок, packer - чем
// упакован (nullptr - ничем). false - модуля нет.
bool find_module(Modules& m, uint8_t*& file, uint32_t& len, memory::PsramStore& psram, Track& out) {
    uint32_t at = find_any(m, file, len);
    if (at < len) {
        file   += at;
        len    -= at;
        out.at  = at;
        return true;
    }
    uint8_t* const unpacked = memory::psram_temp_new<uint8_t>(psram, kUnpackMax);
    if (unpacked == nullptr) return false;
    for (at = 0; at < len; ++at) {
        const char* packer = nullptr;
        const uint32_t n   = unpack(file + at, len - at, unpacked, &packer);
        const uint32_t s   = n != 0 ? find_any(m, unpacked, n) : 0;
        if (s >= n) continue;
        file       = unpacked + s;
        len        = n - s;
        out.at     = at;
        out.packer = packer;
        return true;
    }
    return false;
}

// Модуль кадр за кадром: песня, ещё раз её петля и время затухания; после
// кадра - пауза кадра (у частоты не 50 и не 60 - точной длины с переносом
// остатка). Возвращает число отсчётов 44100 Гц.
uint32_t render(Modules& m, Writer& w, void (*service)(void*), void* user) {
    const uint32_t rate = m.rate();
    uint32_t samples = 0, frames = 0, rest = 0, fade = kFadeSeconds * rate;
    while (samples < kMaxSeconds * vgm::kRate) {
        if (service != nullptr && (frames & 255u) == 0) service(user);
        if (m.loops() >= vgm::kTrackLoops) {
            if (fade == 0) break;
            --fade;
        }
        m.frame(w, frames == 0);
        rest             += vgm::kRate;
        const uint32_t n  = rest / rate;
        rest             %= rate;
        w.wait(n);
        samples += n;
        ++frames;
    }
    w.put(kCmdEnd);
    return samples;
}

// Байт CP866 в UTF-16 для тега GD3: ASCII, кириллица; прочее - '?'.
uint16_t utf16(uint8_t c) {
    if (c < 0x80) return c;
    if (c < 0xB0) return static_cast<uint16_t>(0x0410 + (c - 0x80));              // А-п
    if (c >= 0xE0 && c < 0xF0) return static_cast<uint16_t>(0x0440 + (c - 0xE0)); // р-я
    if (c == 0xF0) return 0x0401;
    if (c == 0xF1) return 0x0451;
    return '?';
}

// Тег GD3: название, система, автор; остальные поля пустые.
void gd3(Writer& w, const char* title, const char* system, const char* author) {
    const char* fields[kGd3Fields] = {title, "", "", "", system, "", author, "", "", "", ""};
    uint32_t units                 = 0;
    for (const char* f : fields) {
        units += static_cast<uint32_t>(std::strlen(f)) + 1u;
    }
    const char head[] = {'G', 'd', '3', ' ', 0, 1, 0, 0};
    for (char b : head) {
        w.put(static_cast<uint8_t>(b));
    }
    const uint32_t bytes = units * 2u;
    for (uint32_t i = 0; i < 4; ++i) {
        w.put(static_cast<uint8_t>(bytes >> (8 * i)));
    }
    for (const char* f : fields) {
        for (const char* p = f;; ++p) {
            const uint16_t u = utf16(static_cast<uint8_t>(*p));
            w.put(static_cast<uint8_t>(u));
            w.put(static_cast<uint8_t>(u >> 8));
            if (*p == '\0') break;
        }
    }
}

// Строка в out не длиннее cap - 1.
void copy_text(char* out, uint32_t cap, const char* text) {
    uint32_t n = 0;
    while (n + 1u < cap && text[n] != '\0') {
        out[n] = text[n];
        ++n;
    }
    out[n] = '\0';
}

// Приёмы на AY/YM по смене регистров за секунду. Громкость канала чаще
// kFast раз в секунду - таймер помимо PLAY (тот пишет 50-200 раз): значение
// чередуется через одно (v[n] == v[n-2]) - SID, прямоугольник громкостью;
// иначе - цифра. R13 чаще kFast - sync-buzzer, микшер R7 - SID.
struct Tricks {
    static constexpr uint32_t kFast = 400;
    uint32_t count[5]               = {}; // громкость A, B, C, R13, R7
    uint32_t swing[3]               = {}; // смен громкости, вернувших значение через одно
    uint8_t last[3][2]              = {};
    uint32_t window                 = 0; // отсчётов в секунде
    std::atomic<uint32_t> found{0};

    // Без встраивания: одна копия в горячей секции на оба приёмника записей
    // (.ay и KSS/SAP/SNDH).
    SOUNDSINTH_NOINLINE SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    void write(uint8_t reg, uint8_t val) {
        reg &= 0x0Fu;
        if (reg >= 8 && reg <= 10) {
            const uint32_t c  = reg - 8u;
            swing[c]         += val == last[c][0] ? 1u : 0u;
            last[c][0]        = last[c][1];
            last[c][1]        = val;
            ++count[c];
        } else if (reg == 13 || reg == 7) {
            ++count[reg == 13 ? 3 : 4];
        }
    }
    // Раз в кадр - во флеше.
    SOUNDSINTH_NOINLINE void advance(uint32_t samples) {
        window += samples;
        if (window < 44100u) return;
        window       -= 44100u;
        uint32_t got  = 0;
        for (uint32_t c = 0; c < 3; ++c) {
            if (count[c] >= kFast) got |= swing[c] * 2u > count[c] ? kTrickSid : kTrickDigi;
        }
        if (count[3] >= kFast) got |= kTrickBuzzer;
        if (count[4] >= kFast) got |= kTrickSid;
        if (got != 0) found.fetch_or(got, std::memory_order_relaxed);
        for (uint32_t& n : count) {
            n = 0;
        }
        for (uint32_t& n : swing) {
            n = 0;
        }
    }
};

// Поток .ay, KSS, SAP и SNDH: процессор исполняется по ходу игры, кадр
// машины - кусок журнала в буфере подачи плеера VGM. Живёт в арене трека.
struct EmuStream {
    static constexpr uint32_t kFeedBytes   = 32u * 1024u;
    static constexpr uint32_t kReportEvery = 500; // кадров между строками замера

    bool kss = false, sap = false, sndh = false;
    AyEmul ay;
    Kss ks;
    Sap sp;
    Sndh sn;
    uint8_t prev[3][kSaaRegs] = {}; // AY, SAA и второй AY: записанное, для записи изменений
    uint32_t frame = 0, frames = 0, frame_samples = AyEmul::kFrameSamples;
    // Кусок кадра: куда, сколько занято, предел, отсчёт последней записи.
    uint8_t* out = nullptr;
    uint32_t at = 0, cap = 0, now = 0;
    // Замер: время процессора и приёмника за кадр; записей, не влезших в кусок.
    uint32_t busy_us = 0, worst_us = 0, dropped = 0;
    Tricks tricks;

    // Место под запись n байт с худшей паузой перед ней и резервом
    // закрывающей паузы кадра: иначе запись отбрасывается целиком, и время
    // кадра не теряется.
    bool room(uint32_t n) {
        if (at + 3u + n + 3u <= cap) return true;
        ++dropped;
        return false;
    }

    // Команда целиком или ничего: обрывок сломал бы журнал.
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    void put(const uint8_t* b, uint32_t n) {
        if (at + n > cap) return;
        std::memcpy(out + at, b, n);
        at += n;
    }
    // Пауза до отсчёта s кадра: до 16 отсчётов - одним байтом.
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    void wait_to(uint32_t s) {
        if (s <= now) return;
        const uint32_t n = s - now;
        now              = s;
        if (n == 882 || n == 735) {
            const uint8_t b = n == 882 ? kCmdWait50 : kCmdWait60;
            put(&b, 1);
        } else if (n <= 16) {
            const uint8_t b = static_cast<uint8_t>(0x6F + n);
            put(&b, 1);
        } else {
            const uint8_t b[3] = {kCmdWait, static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8)};
            put(b, 3);
        }
    }
    // .ay: повтор значения не пишется, кроме R13 AY и огибающих и сброса SAA;
    // бипер - переключение: фаза (reg) и уровень (val).
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    static void ay_write(void* self, uint32_t sample, uint32_t chip, uint8_t reg, uint8_t val) {
        auto& e = *static_cast<EmuStream*>(self);
        if (chip == 2) {
            if (!e.room(2)) return;
            e.wait_to(sample);
            const uint8_t b[2] = {kCmdBeeper, static_cast<uint8_t>((val != 0 ? 0x80u : 0u) | reg)};
            e.put(b, sizeof(b));
            return;
        }
        const bool ay     = chip != 1;
        const uint32_t at = chip == 3 ? 2u : chip;
        if (ay) val &= soundsinth::chips::AyChip::kRegMask[reg];
        const bool always = ay ? reg == 13 : reg >= 0x18;
        if ((!always && val == e.prev[at][reg]) || !e.room(3)) return;
        e.prev[at][reg] = val;
        if (ay) e.tricks.write(reg, val);
        e.wait_to(sample);
        const uint8_t b[3] = {ay ? kCmdAy : kCmdSaa, static_cast<uint8_t>(chip == 3 ? reg | 0x80u : reg), val};
        e.put(b, 3);
    }
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    static void kss_write(void* self, uint32_t sample, const uint8_t* bytes, uint32_t n) {
        auto& e = *static_cast<EmuStream*>(self);
        if (!e.room(n)) return;
        if (bytes[0] == kCmdAy) e.tricks.write(bytes[1], bytes[2]);
        e.wait_to(sample);
        e.put(bytes, n);
    }
    // Подача: кадр машины в buf; после последнего кадра - 0.
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    static uint32_t more(void* self, uint8_t* buf, uint32_t room, uint32_t* samples) {
        auto& e = *static_cast<EmuStream*>(self);
        if (e.frame >= e.frames) {
            *samples = 0;
            return 0;
        }
        e.out = buf;
        e.at  = 0;
        e.cap = room;
        e.now = 0;
#if PICO_ON_DEVICE
        const uint32_t t0 = platform::mono_us();
#endif
        // Период кадра SAP, SNDH и .ay Пентагона - не целое число отсчётов:
        // дробь копит эмулятор.
        const uint32_t period = e.sap ? e.sp.period_samples() : e.sndh ? e.sn.period_samples() : e.kss ? e.frame_samples : e.ay.period_samples();
        if (e.sndh) {
            e.sn.frame(SndhSink{&e, &EmuStream::kss_write});
        } else if (e.sap) {
            e.sp.frame(SapSink{&e, &EmuStream::kss_write});
        } else if (e.kss) {
            e.ks.frame(KssSink{&e, &EmuStream::kss_write});
        } else {
            e.ay.frame(AySink{&e, &EmuStream::ay_write});
        }
        e.wait_to(period);
        e.tricks.advance(period);
        ++e.frame;
#if PICO_ON_DEVICE
        // Замер на плате: время кадра процессора со всеми записями.
        const uint32_t dt  = platform::mono_us() - t0;
        e.busy_us         += dt;
        e.worst_us         = dt > e.worst_us ? dt : e.worst_us;
        if (e.frame % kReportEvery == 0) {
            debug_logf("emu: cpu %" PRIu32 " us per frame, worst %" PRIu32 " us, frame %" PRIu32 ", dropped %" PRIu32 ", tricks %" PRIx32 "\n",
                       e.busy_us / kReportEvery, e.worst_us, e.frame, e.dropped, e.tricks.found.load(std::memory_order_relaxed));
            e.busy_us = e.worst_us = 0;
        }
#endif
        *samples = period;
        return e.at;
    }
};

// Строй нот .ay - машина: отклонение тонов от равномерного строя A = 440 при
// AY 1.75 МГц, среднее по кругу (оборот - 100 центов). Таблицы нот под
// Пентагон (1.75 МГц) дают около 0, под Spectrum 128 (1.7734 МГц) - около
// -23 центов (1200 * log2(1.75 / 1.7734)) и ниже.
// Без libm (errno тянет _impure_data и __sf): log2 фиксированной точкой,
// ноты по 100 корзинам центов, среднее - сдвиг с наибольшей проекцией.
constexpr int16_t kCos100[100] = {
    32767,  32702,  32509,  32187,  31738,  31163,  30466,  29648,  28714,  27666,  26509,  25247,  23886,  22431,  20886,  19260,  17557,
    15786,  13952,  12062,  10126,  8149,   6140,   4107,   2057,   0,      -2057,  -4107,  -6140,  -8149,  -10126, -12062, -13952, -15786,
    -17557, -19260, -20886, -22431, -23886, -25247, -26509, -27666, -28714, -29648, -30466, -31163, -31738, -32187, -32509, -32702, -32767,
    -32702, -32509, -32187, -31738, -31163, -30466, -29648, -28714, -27666, -26509, -25247, -23886, -22431, -20886, -19260, -17557, -15786,
    -13952, -12062, -10126, -8149,  -6140,  -4107,  -2057,  0,      2057,   4107,   6140,   8149,   10126,  12062,  13952,  15786,  17557,
    19260,  20886,  22431,  23886,  25247,  26509,  27666,  28714,  29648,  30466,  31163,  31738,  32187,  32509,  32702,
};
constexpr int64_t kLog2A440 = 521507; // log2(1750000 / 16 / 440), Q16

// log2(v), Q16; v от 1 до 4095.
int64_t log2_q16(uint32_t v) {
    uint32_t msb = 0;
    while ((v >> (msb + 1u)) != 0) {
        ++msb;
    }
    uint64_t m  = static_cast<uint64_t>(v) << (30u - msb); // [1, 2) в Q30
    int64_t out = static_cast<int64_t>(msb) << 16;
    for (int32_t bit = 15; bit >= 0; --bit) {
        m = (m * m) >> 30;
        if (m >= (uint64_t{1} << 31)) {
            m   >>= 1;
            out  |= int64_t{1} << bit;
        }
    }
    return out;
}

struct Tuning {
    uint16_t bins[100] = {};
    uint32_t n         = 0;

    void frame(const uint8_t* r) {
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t per = r[2 * c] | (r[2 * c + 1] & 15u) << 8;
            if (((r[7] >> c) & 1u) != 0 || (r[8 + c] & 0x1Fu) == 0 || per < 16 || n >= 0xFFFFu) continue;
            const int64_t cents = (1200 * (kLog2A440 - log2_q16(per)) + 32768) >> 16;
            ++bins[static_cast<uint32_t>((cents % 100 + 100) % 100)];
            ++n;
        }
    }
    // Среднее отклонение в центах (-50..49) и сосредоточенность в тысячных.
    void mean(int32_t& offset, uint32_t& focus) const {
        int64_t best = INT64_MIN;
        uint32_t at  = 0;
        for (uint32_t o = 0; o < 100; ++o) {
            int64_t s = 0;
            for (uint32_t b = 0; b < 100; ++b) {
                s += static_cast<int64_t>(bins[b]) * kCos100[(b + 100u - o) % 100u];
            }
            if (s > best) {
                best = s;
                at   = o;
            }
        }
        offset = at >= 50u ? static_cast<int32_t>(at) - 100 : static_cast<int32_t>(at);
        focus  = n != 0 && best > 0 ? static_cast<uint32_t>(best * 1000 / (static_cast<int64_t>(n) * 32767)) : 0u;
    }
};

// Пробный прогон (чипы, бипер, CPC) в проигрывателях загрузки; затем
// эмулятор заново в постоянной памяти трека, заголовок VGM с тегом и
// начальными записями (по ним плеер заводит чипы) и плеер с подачей.
bool load_emulated(Modules& m, const uint8_t* file, uint32_t len, memory::TrackMemory& mem, uint8_t layout, bool ym, const char* title, const char* system,
                   const char* author, Track& out, const char** error) {
    constexpr uint32_t kProbeFrames = 150;
    constexpr uint32_t kTuneFrames  = 1500; // 30 с
    constexpr uint32_t kTuneNotes   = 300;
    constexpr uint32_t kTuneMin     = 30;  // нот меньше - строй не решает
    constexpr uint32_t kTuneFocus   = 495; // тысячных: разброс шире - таблица не равномерная
    // Таблицы нот при 1.75 МГц: SoundTracker, PT2, ASC, PT3 "ST" - около -25
    // центов (под 1.7734 МГц), PT3.4 ASM - около 0 (Пентагон); основная и
    // "Real" PT3 - около +29, ни под одну машину. По коллекции .ay: -38..-22 и 0.
    constexpr int32_t kTuneNear    = 8;   // Пентагон: |отклонение| не больше
    constexpr int32_t kTune128     = -27; // середина окна 128K
    constexpr int32_t kTune128Near = 10;
    const bool kss                 = m.kind == Modules::Kind::Kss;
    const bool sap                 = m.kind == Modules::Kind::Sap;
    const bool sndh                = m.kind == Modules::Kind::Sndh;
    bool beeper = false, saa = false, ay = true, cpc = false, ts = false, pentagon = false;
    uint32_t ay_hz = soundsinth::chips::kAyClockHz;
    Tuning tuning;
    uint8_t kss_chips = 0;
    uint32_t song = 0, length = 0;
    if (sndh) {
        system = "Atari ST";
    } else if (sap) {
        length = m.sap.periods();
    } else if (kss) {
        const KssSink sink{nullptr, [](void*, uint32_t, const uint8_t*, uint32_t) {}};
        for (uint32_t i = 0; i < kProbeFrames; ++i) {
            if (m.service != nullptr) m.service(m.user);
            m.kss.frame(sink);
        }
        kss_chips = static_cast<uint8_t>(m.kss.chips() | m.kss.flagged());
        song      = m.kss.song();
        length    = Kss::kFrames;
    } else {
        const AySink sink{nullptr, [](void*, uint32_t, uint32_t, uint8_t, uint8_t) {}};
        // Строй - дольше пробы, пока не наберётся нот: вступление бывает тихим.
        for (uint32_t i = 0; i < kProbeFrames || (i < kTuneFrames && tuning.n < kTuneNotes); ++i) {
            if (m.service != nullptr) m.service(m.user);
            m.ayemul.frame(sink);
            tuning.frame(m.ayemul.regs(0));
        }
        beeper = m.ayemul.beeper_toggles() >= 16;
        saa    = m.ayemul.saa_used();
        ts     = m.ayemul.ts_used();
        ay     = m.ayemul.ay_used() || beeper || !saa;
        cpc    = m.ayemul.cpc();
        length = m.ayemul.length();
        system = saa ? "SAM Coupe" : cpc ? "Amstrad CPC" : system;
        // ZX: машина по строю нот; неясный строй - 1.75 МГц и 50 Гц.
        int32_t off    = 0;
        uint32_t focus = 0;
        tuning.mean(off, focus);
        if (!saa && !cpc && tuning.n >= kTuneMin && focus >= kTuneFocus) {
            if (off >= -kTuneNear && off <= kTuneNear) {
                pentagon = true;
                system   = "Pentagon";
            } else if (off >= kTune128 - kTune128Near && off <= kTune128 + kTune128Near) {
                ay_hz  = 1773400;
                system = "ZX Spectrum 128";
            }
        }
    }
    // m - во временном буфере: после scratch_leave его место берёт арена.
    const int32_t sap_song = sap ? static_cast<int32_t>(m.sap.song()) : 0;
    memory::scratch_leave(mem.scratch, memory::Scratch::AyModule);
    auto fail = [error](const char* why) {
        *error = why;
        return false;
    };

    const uint32_t zbytes = sndh ? Sndh::ram_need(len) : sap ? Sap::kMemBytes : kss ? Kss::kMemBytes : AyEmul::kMemBytes;
    uint8_t* const zmem   = memory::psram_resident_new<uint8_t>(mem.psram, zbytes);
    uint8_t* const copy   = kss ? memory::psram_resident_new<uint8_t>(mem.psram, len) : nullptr;
    uint8_t* const feed   = memory::psram_resident_new<uint8_t>(mem.psram, EmuStream::kFeedBytes);
    EmuStream* const e    = memory::arena_new<EmuStream>(mem.resident);
    if (zmem == nullptr || feed == nullptr || (kss && copy == nullptr) || e == nullptr) return fail("no memory for the emulated machine");
    e->kss  = kss;
    e->sap  = sap;
    e->sndh = sndh;
    if (sndh) {
        // Окно держит Z80 с начала загрузки; 68000 до этого не исполнялся.
        platform::hot_code_load(platform::HotCode::M68k);
        if (!e->sn.open(file, len, zmem, zbytes)) return fail("the SNDH INIT did not return");
        length = e->sn.periods();
        title  = e->sn.title();
        author = e->sn.composer();
        layout = 2; // YM у ST - моно
    } else if (sap) {
        if (!e->sp.open(file, len, zmem, sap_song)) return fail("the SAP INIT did not return");
    } else if (kss) {
        std::memcpy(copy, file, len);
        e->ks.open(copy, len, zmem, song);
    } else {
        e->ay.open(file, len, zmem);
        e->ay.set_beeper(!saa && !cpc);
        e->ay.set_frame_ticks(pentagon ? AyEmul::kPentagonTicks : AyEmul::kFrameTicks);
    }
    const uint32_t rate = sndh ? e->sn.rate() : sap ? e->sp.rate() : kss ? 60u : 50u;
    e->frame_samples    = vgm::kRate / rate;
    e->frames           = length + kFadeSeconds * rate;
    // Файл больше не нужен: временное уходит вместе с хвостом блока.
    memory::psram_freeze_pattern_zone(mem.psram);

    Writer w;
    w.out = feed;
    w.cap = EmuStream::kFeedBytes;
    std::memset(feed, 0, kLogHeader);
    w.at = kLogHeader;
    gd3(w, title, system, author);
    const uint32_t data = w.at;
    // Начальные записи - состояние чипа после сброса: плеер заводит только
    // чипы, в которые журнал пишет.
    if (sndh) {
        w.put3(kCmdAy, 8, 0);
    } else if (sap) {
        w.put3(0xBB, 0x08, 0);
        if (e->sp.stereo()) w.put3(0xBB, 0x88, 0);
    } else if (kss) {
        if ((kss_chips & Kss::kAy) != 0) w.put3(kCmdAy, 8, 0);
        if ((kss_chips & Kss::kScc) != 0) {
            w.put3(0xD2, 2, 0);
            w.put(0);
        }
        if ((kss_chips & Kss::kOpll) != 0) w.put3(0x51, 0x0E, 0);
        if ((kss_chips & Kss::kY8950) != 0) w.put3(0x5C, 0xB0, 0);
        if ((kss_chips & Kss::kSn) != 0) {
            w.put(0x50);
            w.put(0x9F);
        }
    } else {
        if (ay) w.put3(kCmdAy, 8, 0);
        if (ts) w.put3(kCmdAy, 0x88, 0);
        if (saa) w.put3(kCmdSaa, 0x1C, 0);
    }
    static constexpr uint8_t kSign[4] = {'V', 'g', 'm', ' '};
    std::memcpy(feed, kSign, sizeof(kSign));
    w.le32(0x08, 0x171);
    w.le32(0x14, kLogHeader - 0x14u);
    w.le32(0x18, sndh  ? static_cast<uint32_t>(static_cast<uint64_t>(e->frames) * e->sn.period_cycles() * vgm::kRate / Sndh::kCpuHz)
                 : sap ? static_cast<uint32_t>(static_cast<uint64_t>(e->frames) * e->sp.period_cycles() * vgm::kRate / e->sp.clock())
                 : kss ? e->frames * e->frame_samples
                       : static_cast<uint32_t>(static_cast<uint64_t>(e->frames) * e->ay.frame_ticks() * AyEmul::kSampleMul / AyEmul::kSampleDiv));
    w.le32(0x24, rate);
    w.le32(0x34, data - 0x34u);
    if (sndh) {
        w.le32(0x74, Sndh::kYmHz);
        feed[0x78] = 0x10; // YM2149
        feed[0x79] = 0x03; // один выход: каналы ST соединены на 1 кОм

        // DMA STE: поле 0xE8, такт звука 8010613 / 4.
        w.le32(0xE8, Sndh::kYmHz | kStandby);
    } else if (sap) {
        // POKEY точной модели, поле 0xEC; разряд 31 - пара по сторонам.
        w.le32(0xEC, e->sp.clock() | (e->sp.stereo() ? 0xC0000000u : 0u));
    } else if (kss) {
        // Частоты MSX и Sega: Z80 3579545 Гц, AY и SCC - половина.
        if ((kss_chips & Kss::kAy) != 0) w.le32(0x74, 1789772);
        if ((kss_chips & Kss::kScc) != 0) w.le32(0x9C, 1789772);
        if ((kss_chips & Kss::kOpll) != 0) w.le32(0x10, 3579545);
        if ((kss_chips & Kss::kY8950) != 0) w.le32(0x58, 3579545);
        if ((kss_chips & Kss::kSn) != 0) {
            w.le32(0x0C, 3579545);
            feed[0x28] = 0x09; // обратная связь и ширина регистра шума Sega
            feed[0x2A] = 16;
        }
    } else {
        // AY у CPC - 1 МГц; бипер ZX - отдельный чип в поле 0xE4 с kStandby:
        // порт мог молчать в пробном прогоне. TurboSound - пара AY.
        if (ay) w.le32(0x74, (cpc ? 1000000u : ay_hz) | (ts ? 0x40000000u : 0u));
        if (!saa && !cpc) w.le32(0xE4, 3500000u | kStandby); // частота Z80: в телеметрии рядом с именем
        if (saa) w.le32(0xC8, kSaaClockHz);
        feed[0x78] = ym ? 0x10 : 0x00;
        feed[0x79] = 0x01;
    }

    vgm::Info info;
    if (!vgm::parse(feed, w.at, info) || info.count == 0) return fail("the module log is broken");
    const size_t need         = vgm::Player::memory_need(info);
    void* const chip_mem      = memory::arena_alloc(mem.resident, need, 8);
    vgm::Player* const player = memory::arena_new<vgm::Player>(mem.resident);
    if (chip_mem == nullptr || player == nullptr) return fail("no memory for the module chips");
    player->set_ay_layout(layout);
    if (!player->open_feed(feed, w.at, EmuStream::kFeedBytes, vgm::Feed{e, &EmuStream::more}, chip_mem, need)) return fail("no memory for the module chips");
    out.player    = player;
    out.frames    = e->frames;
    out.log_bytes = EmuStream::kFeedBytes;
    out.tricks    = &e->tricks.found;
    // Частота кадров с сотыми: у Пентагона 48.83, у SAP - по строкам кадра.
    out.frame_centi_hz = pentagon ? (3500000u * 100u + AyEmul::kPentagonTicks / 2u) / AyEmul::kPentagonTicks
                         : sap    ? static_cast<uint32_t>((static_cast<uint64_t>(e->sp.clock()) * 100u + e->sp.period_cycles() / 2u) / e->sp.period_cycles())
                                  : rate * 100u;
    return true;
}

} // namespace

bool sniff(const uint8_t* head, uint32_t head_bytes, const uint8_t* tail, uint32_t size) {
    if (size > kMaxFile) return false;
    const uint32_t avail     = size < head_bytes ? size : head_bytes;
    const bool signed_format = Tfd::sniff(head, avail) || Tfc::sniff(head, avail) || ETracker::sniff(head, avail, size) >= 0 ||
                               Dump::sniff(head, avail, size) || AyEmul::sniff(head, avail) || Kss::sniff(head, avail) || Sap::sniff(head, avail) ||
                               Sndh::sniff(head, avail);
    if (signed_format) return true;
    uint32_t s1 = size, s2 = 0;
    if (ts_footer(tail, size, s1, s2)) size = s1;
    return Pt3::sniff(head, size < head_bytes ? size : head_bytes);
}

bool load_track(soundsinth::io::ByteSource src, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out, const char** error, void (*service)(void*),
                void* user, bool search) {
    auto fail = [error](const char* why) {
        *error = why;
        return false;
    };
    memory::track_memory_reset_for_new_track(mem);
    // Ядро Z80 - в окно сменного кода раньше проигрывателей загрузки: они
    // встают на вершину пула, а пробный прогон .ay и KSS исполняет Z80.
    // SNDH перед INIT ставит в окно ядро 68000.
    if (!memory::track_hot_code(mem, platform::HotCode::Z80)) return fail("no room for the Z80 core");
    const uint32_t whole = src.size(src.self);
    if (whole > kMaxFile) return fail("the module is longer than 1 MB");
    uint8_t* file = memory::psram_temp_new<uint8_t>(mem.psram, whole);
    if (file == nullptr) return fail("the module does not fit PSRAM");
    if (!src.seek(src.self, 0) || src.read(src.self, file, whole) != whole) return fail("the module was not read to the end");

    void* const room = memory::scratch_take(mem.scratch, memory::Scratch::AyModule, sizeof(Modules));
    if (room == nullptr) return fail("no room for the module players");
    auto leave   = [&mem]() { memory::scratch_leave(mem.scratch, memory::Scratch::AyModule); };
    Modules* m   = new (room) Modules();
    m->image     = memory::psram_temp_new<uint8_t>(mem.psram, Stc::kImageMax);
    m->psram     = &mem.psram;
    m->service   = service;
    m->user      = user;
    uint32_t len = whole;
    if (search) {
        if (!find_module(*m, file, len, mem.psram, out)) {
            leave();
            return false;
        }
    } else if (const char* why = open_modules(*m, file, len); why != nullptr) {
        leave();
        return fail(why);
    }
    const Modules::Kind kind = m->kind;
    char title[72] = {}, author[72] = {};
    const char* system = "ZX Spectrum";
    uint16_t version   = 0;
    switch (kind) {
        case Modules::Kind::ETracker:
            system  = "SAM Coupe";
            version = 0x100;
            std::memcpy(out.format, "COP", 4);
            break;
        case Modules::Kind::Tfd:
            copy_text(title, sizeof(title), m->tfd.text().title);
            copy_text(author, sizeof(author), m->tfd.text().author);
            std::memcpy(out.format, "TFD", 4);
            break;
        case Modules::Kind::Tfc: {
            copy_text(title, sizeof(title), m->tfc.text().title);
            copy_text(author, sizeof(author), m->tfc.text().author);
            const char* v = m->tfc.version(); // "1.1"
            if (v[0] >= '0' && v[0] <= '9' && v[2] >= '0' && v[2] <= '9') version = static_cast<uint16_t>((v[0] - '0') << 8 | (v[2] - '0') << 4);
            std::memcpy(out.format, "TFC", 4);
            break;
        }
        case Modules::Kind::Tfe:
            m->tfe.text(false, title, sizeof(title));
            m->tfe.text(true, author, sizeof(author));
            version = m->tfe.v13() ? 0x130 : 0x100;
            std::memcpy(out.format, m->tfe.v13() ? "TFE" : "TF0", 4);
            break;
        case Modules::Kind::Pt2:
            m->pt2.title(title, sizeof(title));
            version = 0x200;
            std::memcpy(out.format, "PT2", 4);
            break;
        case Modules::Kind::Stc: {
            static constexpr char kNames[3][4] = {"STC", "ST1", "ST3"};
            const auto v                       = static_cast<uint32_t>(m->stc.variant());
            m->stc.title(title, sizeof(title));
            version = v == 2 ? 0x300 : 0x100;
            std::memcpy(out.format, kNames[v], 4);
            break;
        }
        case Modules::Kind::Asc:
            m->asc.text(false, title, sizeof(title));
            m->asc.text(true, author, sizeof(author));
            version = static_cast<uint16_t>(m->asc.version() << 8);
            std::memcpy(out.format, "ASC", 4);
            break;
        case Modules::Kind::Stp:
            m->stp.title(title, sizeof(title));
            version = 0x100;
            std::memcpy(out.format, "STP", 4);
            break;
        case Modules::Kind::Pt1:
            m->pt1.title(title, sizeof(title));
            version = 0x100;
            std::memcpy(out.format, "PT1", 4);
            break;
        case Modules::Kind::Gtr:
            m->gtr.title(title, sizeof(title));
            version = static_cast<uint16_t>(0x100u | m->gtr.version() << 4);
            std::memcpy(out.format, "GTR", 4);
            break;
        case Modules::Kind::Psm:
            m->psm.title(title, sizeof(title));
            version = 0x100;
            std::memcpy(out.format, "PSM", 4);
            break;
        case Modules::Kind::Ftc:
            m->ftc.title(title, sizeof(title));
            version = static_cast<uint16_t>(0x100u | (m->ftc.minor_version() / 10u) << 4 | m->ftc.minor_version() % 10u);
            std::memcpy(out.format, "FTC", 4);
            break;
        case Modules::Kind::Psc:
            m->psc.text(false, title, sizeof(title));
            m->psc.text(true, author, sizeof(author));
            version = static_cast<uint16_t>(m->psc.version() != 0 ? m->psc.version() / 100u << 8 | (m->psc.version() / 10u % 10u) << 4 | m->psc.version() % 10u
                                                                  : 0x100u);
            std::memcpy(out.format, "PSC", 4);
            break;
        case Modules::Kind::Dump: {
            // Машина - по частоте из файла (YM5/6, VTX, MYM бывают с разных машин);
            // без частоты - по формату: PSG - ZX, YM2/3 - Atari ST.
            static constexpr char kNames[5][4]   = {"PSG", "YM", "VTX", "AYC", "MYM"};
            static constexpr const char* kSys[5] = {"ZX Spectrum", "Atari ST", "ZX Spectrum", "Amstrad CPC", ""};
            const auto k                         = static_cast<uint32_t>(m->dump.kind());
            m->dump.text(false, title, sizeof(title));
            m->dump.text(true, author, sizeof(author));
            // MYM: 1.7734 - частота MYMPlay, не машины (туда пересчитаны и мелодии ST).
            const bool mym = m->dump.kind() == Dump::Kind::Mym;
            system         = mym && m->dump.clock() != 3546800u ? "" : m->dump.clock() != 0 ? system_by_clock(m->dump.clock()) : kSys[k];
            version        = static_cast<uint16_t>(m->dump.version());
            std::memcpy(out.format, kNames[k], 4);
            break;
        }
        case Modules::Kind::Kss: {
            system = m->kss.gg() ? "Game Gear" : m->kss.sega() ? "Sega Master System" : "MSX";
            // Название - номер песни: в KSS названий нет.
            const uint32_t song = m->kss.song();
            const char text[]   = {
                's', 'o', 'n', 'g', ' ', static_cast<char>('0' + song / 100), static_cast<char>('0' + song / 10 % 10), static_cast<char>('0' + song % 10),
                '\0'};
            copy_text(title, sizeof(title), text);
            std::memcpy(out.format, "KSS", 4);
            break;
        }
        case Modules::Kind::Sndh:
            std::memcpy(out.format, "SND", 4);
            break;
        case Modules::Kind::Sap:
            copy_text(title, sizeof(title), m->sap.name());
            copy_text(author, sizeof(author), m->sap.author());
            system = "Atari XL/XE";
            std::memcpy(out.format, "SAP", 4);
            break;
        case Modules::Kind::AyEmul:
            m->ayemul.text(false, title, sizeof(title));
            m->ayemul.text(true, author, sizeof(author));
            std::memcpy(out.format, "AY", 3);
            break;
        case Modules::Kind::Sqt:
            version = 0x100;
            std::memcpy(out.format, "SQT", 4);
            break;
        default:
            m->pt3[0].text(false, title, sizeof(title));
            m->pt3[0].text(true, author, sizeof(author));
            version = static_cast<uint16_t>(0x300u | static_cast<uint32_t>(file[13] >= '0' && file[13] <= '9' ? file[13] - '0' : 6) << 4);
            std::memcpy(out.format, "PT3", 4);
            break;
    }
    if (kind == Modules::Kind::AyEmul || kind == Modules::Kind::Kss || kind == Modules::Kind::Sap || kind == Modules::Kind::Sndh) {
        return load_emulated(*m, file, len, mem, layout, ym, title, system, author, out, error);
    }
    // Два прохода: длина журнала, затем сам журнал; проигрыватели между
    // ними открываются заново.
    Writer count;
    count.at = kLogHeader;
    render(*m, count, service, user);
    const uint32_t gd3_at = count.at;
    gd3(count, title, system, author);
    Writer log;
    log.out = memory::psram_resident_new<uint8_t>(mem.psram, count.at);
    log.cap = log.out != nullptr ? count.at : 0u;
    // MYM без подписи общий открыватель не опознаёт: второй проход - так же, как первый.
    const bool mym = kind == Modules::Kind::Dump && m->dump.kind() == Dump::Kind::Mym;
    renew(*m);
    if (mym) {
        open_dump(*m, file, len, true);
    } else {
        open_modules(*m, file, len);
    }
    if (log.out == nullptr) {
        leave();
        return fail("the module log does not fit PSRAM");
    }
    std::memset(log.out, 0, kLogHeader);
    log.at                 = kLogHeader;
    const uint32_t chips   = kind == Modules::Kind::Pt3Pair ? 2u : kind == Modules::Kind::Pt3 ? m->pt3[0].chips() : 1u;
    const uint32_t rate    = m->rate();
    const uint32_t samples = render(*m, log, service, user);
    // Частота и тип чипа записи регистров: m после leave() не читать.
    const uint32_t dump_clock = kind == Modules::Kind::Dump ? m->dump.clock() : 0u;
    const int32_t dump_ym     = kind == Modules::Kind::Dump ? m->dump.ym() : -1;
    leave();
    gd3(log, title, system, author);
    // Модуль больше не нужен: временное уходит вместе с хвостом блока.
    memory::psram_freeze_pattern_zone(mem.psram);

    std::memcpy(log.out, "Vgm ", 4);
    log.le32(0x04, log.at - 4u);
    log.le32(0x08, 0x171);
    log.le32(0x14, gd3_at - 0x14u);
    log.le32(0x18, samples);
    log.le32(0x24, rate);
    log.le32(0x34, kLogHeader - 0x34u);
    switch (kind) {
        case Modules::Kind::ETracker:
            log.le32(0xC8, kSaaClockHz);
            break;
        case Modules::Kind::Tfd:
        case Modules::Kind::Tfc:
        case Modules::Kind::Tfe:
            log.le32(0x44, kOpnClockHz | 0x40000000u); // пара
            break;
        default: {
            const uint32_t clock = dump_clock != 0 ? dump_clock : soundsinth::chips::kAyClockHz;
            log.le32(0x74, clock | (chips == 2 ? 0x40000000u : 0u));
            log.out[0x78] = (dump_ym >= 0 ? dump_ym != 0 : ym) ? 0x10 : 0x00;
            log.out[0x79] = 0x01;
            break;
        }
    }

    vgm::Info info;
    if (!vgm::parse(log.out, log.at, info) || info.count == 0) return fail("the module log is broken");
    const size_t need         = vgm::Player::memory_need(info);
    void* const chip_mem      = memory::arena_alloc(mem.resident, need, 8);
    vgm::Player* const player = memory::arena_new<vgm::Player>(mem.resident);
    if (chip_mem == nullptr || player == nullptr) return fail("no memory for the module chips");
    player->set_ay_layout(layout);
    if (!player->open(log.out, log.at, chip_mem, need, 1)) return fail("no memory for the module chips");

    out.player    = player;
    out.version   = version;
    out.frames    = samples / (vgm::kRate / rate);
    out.log_bytes = log.at;
    // MYM: периоды пересчитаны под MYMPlay - отметка хосту.
    static const std::atomic<uint32_t> recalc{kTrickRecalc};
    out.tricks = mym ? &recalc : nullptr;
    // Источник: при 3546800 Гц - рип CPC, 1 МГц; иначе YM Atari ST, 2 МГц
    // (сверено на Starquake: MYM против SNDH).
    out.origin_hz = !mym ? 0u : dump_clock == 3546800u ? 1000000u : 2000000u;
    return true;
}

} // namespace soundsinth::chiptune
