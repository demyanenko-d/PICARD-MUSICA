// SPDX-License-Identifier: MIT
#pragma once

// Обвязка чипов плеера VGM: PCM-чипы с сэмплами в образах из блоков данных -
// OKIM6295, OKIM6258, K054539, C140, X1-010, GA20, K053260, RF5C68, RF5C164,
// SegaPCM, C352, MultiPCM, YMZ280B.

#include "core/chips/c140.h"
#include "core/chips/c352.h"
#include "core/chips/ga20.h"
#include "core/chips/k053260.h"
#include "core/chips/k054539.h"
#include "core/chips/multipcm.h"
#include "core/chips/okim6258.h"
#include "core/chips/okim6295.h"
#include "core/chips/rf5c.h"
#include "core/chips/segapcm.h"
#include "core/chips/x1_010.h"
#include "core/chips/ymz280b.h"
#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

using chips::C140;
using chips::C352;
using chips::Ga20;
using chips::K053260;
using chips::K054539;
using chips::MultiPcm;
using chips::Okim6258;
using chips::Okim6295;
using chips::Rf5c164;
using chips::Rf5c68;
using chips::SegaPcm;
using chips::X1010;
using chips::Ymz280b;

// Образ ПЗУ чипа в блоках данных вида type: чтение по адресу с памятью
// последнего найденного куска.
struct PcmRom {
    const Blocks& blocks;
    uint8_t type;
    bool second;
    Blocks::RomCursor last{};
    uint32_t seen   = 0;    // кусков таблицы, по которым посчитаны длина и маска
    uint32_t size   = 0;    // объявленная длина образа
    uint32_t mask   = 0;    // адрес по модулю степени двух, накрывающей образ
    uint8_t fill    = 0xff; // не записанное внутри образа
    uint8_t outside = 0;    // за концом образа
    void refresh() {
        if (seen == blocks.rom_count) return;
        seen = blocks.rom_count;
        size = blocks.rom_extent(type, second);
        mask = 0xffffffffu;
        for (uint32_t i = 0; i < 32; i++) {
            if ((1u << i) >= size) {
                mask = (1u << i) - 1u;
                break;
            }
        }
    }
    // Байт образа. Как у VGMPlay: не записанное внутри образа - 0xFF, за его
    // концом - ноль.
    uint8_t byte(uint32_t addr) {
        const RomBlock* b = blocks.rom_find(type, second, addr, last);
        if (b != nullptr) return blocks.data[b->file_offset + (addr - b->start)];
        refresh();
        return addr < size ? fill : outside;
    }
    // Объявленная длина образа.
    uint32_t extent() {
        refresh();
        return size;
    }
    // Адрес по маске образа.
    uint8_t masked(uint32_t addr) {
        refresh();
        return byte(addr & mask);
    }
};

// OKIM6295: регистр - первый байт команды без разряда 7 (второй чип), ПЗУ -
// блоки 0x8B. Счёт на частоте чипа, к выходу - прямой между отсчётами.
struct Okim6295Unit : Unit {
    Okim6295 chip;
    PcmRom rom;
    Lerp<1> lerp;

    Okim6295Unit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) { reg8_write(*this, at, a, b); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// OKIM6258 (X68000): регистр - первый байт команды без разряда 7 (второй
// чип). Данные идут потоком журнала (вид чипа 0x17) в регистр данных.
struct Okim6258Unit : Unit {
    Okim6258 chip;
    Stream stream;
    const Blocks& blocks;
    Lerp<2> lerp;

    Okim6258Unit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void stream_cmd(uint32_t at, const uint8_t* p);
    void run(int32_t* l, int32_t* r, uint32_t n);

private:
    // Поток идёт в регистр данных.
    bool feeds() const { return stream.s.id != kNoStream && stream.reg == kDataReg; }
    static constexpr uint8_t kDataReg = 0x01;
    // Поток опережает чип на столько байт: частота потока в журнале целая, и
    // без запаса очередь пустела бы раз в несколько секунд.
    static constexpr uint32_t kLead  = 8;
    static constexpr uint32_t kFresh = 2; // байт от начала потока, пока он "только что пошёл"
    void rewind();
};

// K054539: команда - порт (разряд 7 - второй чип), регистр, данные; ПЗУ -
// блоки 0x8C. Счёт на частоте вход / 384, стерео.
struct K054539Unit : Unit {
    K054539 chip;
    PcmRom rom;
    Box<2> box;

    K054539Unit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d) { reg16_write(*this, at, a, b, d); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Namco C140: команда - порт (разряд 7 - второй чип), регистр, данные; ПЗУ
// - блоки 0x8D, банки - байт 0x96 заголовка. Счёт на частоте чипа, к выходу -
// прямой между отсчётами.
struct C140Unit : Unit {
    C140 chip;
    PcmRom rom;
    Lerp<2> lerp;

    C140Unit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d) { reg16_write(*this, at, a, b, d); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Seta X1-010: команда - адрес (разряд 15 - второй чип) и данные; ПЗУ -
// блоки 0x91. Счёт на частоте вход / 512, к выходу - прямой.
struct X1010Unit : Unit {
    X1010 chip;
    PcmRom rom;
    Lerp<2> lerp;

    X1010Unit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d) { reg16_write(*this, at, a, b, d); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Irem GA20: регистр - первый байт команды без разряда 7 (второй чип), ПЗУ
// - блоки 0x93. Счёт на частоте вход / 4, моно.
struct Ga20Unit : Unit {
    Ga20 chip;
    PcmRom rom;
    Box<1> box;

    Ga20Unit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) { reg8_write(*this, at, a, b); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Konami K053260: регистр - первый байт команды без разряда 7 (второй чип),
// ПЗУ - блоки 0x8E. Счёт на частоте вход / 32, стерео.
struct K053260Unit : Unit {
    K053260 chip;
    PcmRom rom;
    Box<2> box;

    K053260Unit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) { reg8_write(*this, at, a, b); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Источник заливки ОЗУ чипа: данные блока в файле или кусок банка потока.
struct RamSource {
    const uint8_t* ptr   = nullptr; // данные блока; nullptr - банк
    const Blocks* blocks = nullptr;
    uint8_t type         = 0;
    uint32_t from        = 0;
    Blocks::PcmCursor cur;
    static uint8_t byte(void* ctx, uint32_t i);
};

// RF5C68 и RF5C164: регистры 0xB0/0xB1, байт ОЗУ 0xC1/0xC2, заливка - блоки
// 0xC0/0xC1 и копии 0x68 из банков 1/2. ОЗУ - 64 КБ PSRAM (Unit::ram).
// Счёт на частоте вход / 384, к выходу - прямой. Заливка RF5C68 идёт
// постепенно и читает источник позже: источников два, по очереди.
template <class Core>
struct Rf5cUnit : Unit {
    Core chip;
    const Blocks& blocks;
    Lerp<2> lerp;
    RamSource src[2];
    uint8_t slot  = 0;
    bool attached = false;

    // RF5C164: вариант (разряд 31 частоты) - нулевой отсчёт как -0x7F.
    Rf5cUnit(const Unit& u, const Blocks& b) : Unit(u), blocks(b) {
        if constexpr (std::is_same_v<Core, Rf5c164>) {
            chip.init(spec.clock, spec.variant);
        } else {
            chip.init(spec.clock);
        }
    }
    void attach() {
        if (attached || ram == nullptr) return;
        attached = true;
        chip.attach(ram);
    }
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d);
    void data_cmd(uint32_t at, const uint8_t* p, uint32_t len);
    void run(int32_t* l, int32_t* r, uint32_t n);
};
using Rf5c68Unit  = Rf5cUnit<Rf5c68>;
using Rf5c164Unit = Rf5cUnit<Rf5c164>;

// Sega PCM: команда - адрес (разряд 15 - второй чип) и данные; ПЗУ - блоки
// 0x80, пустое - 0x80 (тишина); банки - слово 0x3C заголовка. Счёт на
// частоте вход / 128, к выходу - прямой.
struct SegaPcmUnit : Unit {
    SegaPcm chip;
    PcmRom rom;
    Lerp<2> lerp;

    SegaPcmUnit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Namco C352: команда 0xE1 - адрес слова (разряд 15 - второй чип) и слово
// данных; ПЗУ - блоки 0x92. Счёт на частоте вход / делитель (байт 0xD6
// заголовка, умноженный на 4; ноль - 288), стерео в 32 разрядах.
struct C352Unit : Unit {
    C352 chip;
    PcmRom rom;
    Box<2> box;

    C352Unit(const Unit& u, const Blocks& b);
    void write(uint32_t /*at*/, uint8_t /*cmd*/, uint8_t /*a*/, uint8_t /*b*/, uint8_t /*d*/) {}
    void long_cmd(uint32_t at, const uint8_t* p);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Sega MultiPCM: регистр - первый байт команды 0xB5 без разряда 7 (второй
// чип), банки - команда 0xC3; ПЗУ - блоки 0x89. Счёт на частоте вход / 180,
// стерео в 32 разрядах.
struct MultiPcmUnit : Unit {
    MultiPcm chip;
    PcmRom rom;
    Box<2> box;

    MultiPcmUnit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Yamaha YMZ280B: команда 0x5D (второй чип - 0xAD) - регистр и данные; ПЗУ
// - блоки 0x86. Счёт на частоте вход / 192, стерео в 32 разрядах.
struct Ymz280bUnit : Unit {
    Ymz280b chip;
    PcmRom rom;
    Box<2> box;

    Ymz280bUnit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

} // namespace soundsinth::vgm
