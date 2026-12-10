// SPDX-License-Identifier: MIT
#pragma once

// Покадровые записи регистров AY: PSG (поток записей с маркерами кадров),
// YM2!-YM6! ST-Sound (и в архиве LHA -lh5-), VTX (заголовок и поток -lh5-),
// AYC Amstrad CPC (поток на регистр, LZ с кольцом), MYM MYMPlay (битовый
// поток фрагментами по 128 кадров, без подписи). Поведение - ZXTune:
// R13 = 0xFF у YM, VTX, AYC не пишется, R14-R15 и спецэффекты YM5/YM6
// отбрасываются; файл с цифровыми ударными не открывается.

#include <cstdint>

#include "core/chiptune/lh5.h"
#include "core/chiptune/pt3.h"

namespace soundsinth::chiptune {

class Dump {
public:
    enum class Kind : uint8_t { Psg, Ym, Vtx, Ayc, Mym };

    // Опознание по началу файла: подписи PSG и YM, заголовок архива LHA с
    // -lh5- и размером YM, поля VTX, шаблон AYC. size - длина файла,
    // head_bytes - сколько байт начала доступно.
    static bool sniff(const uint8_t* d, uint32_t head_bytes, uint32_t size);
    // MYM подписи не имеет: опознаётся разбором всего файла d длиной size.
    static bool sniff_mym(const uint8_t* d, uint32_t size);
    // Сколько байт буфера нужно open(): распакованное, у AYC и кольцо, у MYM
    // кадры до целого фрагмента; 0 - буфер не нужен (PSG, YM без архива) или
    // файл не опознан.
    static uint32_t need(const uint8_t* d, uint32_t size);

    // buf - need() байт (nullptr при need() == 0), work - для -lh5-.
    bool open(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap, Lh5Work* work);

    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    Kind kind() const { return kind_; }
    uint32_t rate() const { return rate_; }
    uint32_t clock() const { return clock_; } // 0 - частота AY по умолчанию
    int32_t ym() const { return ym_; }        // VTX: 1 - YM2149, 0 - AY; -1 - по настройке
    uint32_t version() const { return version_; }
    uint32_t frames() const { return frames_; }
    // Название (author == false) или автор; пустая строка - нет.
    void text(bool author, char* out, uint32_t cap) const;

private:
    bool open_ym(const uint8_t* d, uint32_t size);
    bool open_matrix(const uint8_t* d, uint32_t size, bool interleaved, uint32_t columns);
    uint32_t mym_clock() const;
    uint8_t value(uint32_t reg, uint32_t row) const;
    void psg_writes();

    Kind kind_             = Kind::Psg;
    const uint8_t* d_      = nullptr; // кадры (PSG - поток)
    uint32_t size_         = 0;
    uint32_t frames_       = 0;
    uint32_t columns_      = 14; // байт строки кадра
    bool interleaved_      = true;
    uint32_t loop_         = 0;
    uint32_t row_          = 0;
    uint32_t loops_        = 0;
    uint32_t rate_         = 50;
    uint32_t clock_        = 0;
    int32_t ym_            = -1;
    uint32_t version_      = 0;
    uint32_t start_        = 0; // PSG: первый маркер кадра
    uint32_t pos_          = 0; // PSG: позиция в потоке
    uint32_t pending_      = 0; // PSG: кадров до записей, считая кадр с ними
    const uint8_t* title_  = nullptr;
    const uint8_t* author_ = nullptr;
    uint8_t regs_[kRegs]   = {};
    bool env_              = false;
};

} // namespace soundsinth::chiptune
