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

// Частоты AY в дампах MYM: периоды под ZX Spectrum 128, у рипов CPC - вдвое
// выше.
inline constexpr uint32_t kMymPlayHz   = chips::kZx128AyHz;
inline constexpr uint32_t kMymCpcRipHz = 2 * kMymPlayHz;

class Dump {
public:
    enum class Kind : uint8_t { Psg, Ym, Vtx, Ayc, Mym, Count };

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
    // MYM, уже опознанный sniff_mym: буфер - mym_need() байт, без повторных
    // проверочных разборов потока.
    static uint32_t mym_need(const uint8_t* d, uint32_t size);
    bool open_mym_known(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap);

    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    Kind kind() const { return kind_; }
    uint32_t rate() const { return rate_; }
    uint32_t clock() const { return clock_; } // 0 - частота AY по умолчанию
    // Чип из файла (VTX: "ay"/"ym"); у остальных - по настройке.
    enum class ChipType : uint8_t { BySetting, Ay, Ym };
    ChipType chip_type() const { return chip_type_; }
    // VTX: LayoutMode заголовка (0 моно, 1 ABC, 2 ACB, 3..6 прочие); 0xFF - нет.
    uint8_t layout_mode() const { return layout_mode_; }
    uint32_t version() const { return version_; }
    uint32_t frames() const { return frames_; }
    // YM5/YM6 с эффектами таймеров или ударными: играет их YmFx.
    bool fx() const { return fx_; }
    uint32_t loop() const { return loop_; }
    // Ударные YM5/YM6: блоки "длина (BE32), отсчёты" подряд.
    struct Drums {
        const uint8_t* data = nullptr;
        uint32_t count      = 0;
        bool is_signed      = false;
        bool four_bits      = false; // отсчёт - уже громкость 0-15
    };
    const Drums& drums() const { return drums_; }
    // Отсчёты ударной i < drums().count.
    const uint8_t* drum(uint32_t i, uint32_t& size) const;
    // Байт reg кадра, который отдаст следующий frame(), как в файле.
    uint8_t next(uint32_t reg) const { return value(reg, row_); }
    // Название (author == false) или автор; пустая строка - нет.
    void text(bool author, char* out, uint32_t cap) const;

private:
    bool open_psg(const uint8_t* d, uint32_t size);
    bool open_ym(const uint8_t* d, uint32_t size);
    bool open_lha(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap, Lh5Work* work);
    bool open_vtx(const uint8_t* d, uint32_t size, bool fresh, uint8_t* buf, uint32_t cap, Lh5Work* work);
    bool open_ayc(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap);
    bool open_mym(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap);
    bool open_matrix(const uint8_t* d, uint32_t size, bool interleaved, uint32_t columns);
    bool scan_fx() const;
    uint32_t mym_clock() const;
    uint8_t value(uint32_t reg, uint32_t row) const;
    void psg_writes();
    void frame_psg();
    void frame_matrix();
    void frame_ym2();
    // Маркеры потока PSG: конец кадра; пропуск 4 * n кадров (n - следующий байт).
    static constexpr uint8_t kPsgFrame = 0xff;
    static constexpr uint8_t kPsgSkip  = 0xfe;
    bool at_frame_marker(uint32_t at) const { return at < size_ && d_[at] == kPsgFrame; }
    bool at_skip_marker(uint32_t at) const { return at + 1 < size_ && d_[at] == kPsgSkip; }

    Kind kind_           = Kind::Psg;
    const uint8_t* d_    = nullptr; // кадры (PSG - поток)
    uint32_t size_       = 0;
    uint32_t frames_     = 0;
    uint32_t columns_    = 14; // байт строки кадра
    bool interleaved_    = true;
    uint32_t loop_       = 0;
    uint32_t row_        = 0;
    uint32_t loops_      = 0;
    uint32_t rate_       = 50;
    uint32_t clock_      = 0;
    ChipType chip_type_  = ChipType::BySetting;
    uint8_t layout_mode_ = 0xff;
    uint32_t version_    = 0;
    uint32_t start_      = 0; // PSG: первый маркер кадра
    uint32_t pos_        = 0; // PSG: позиция в потоке
    uint32_t pending_    = 0; // PSG: кадров до записей, считая кадр с ними
    bool fx_             = false;
    Drums drums_;
    const uint8_t* title_       = nullptr;
    const uint8_t* author_      = nullptr;
    uint8_t regs_[kAySoundRegs] = {};
    bool env_                   = false;
};

} // namespace soundsinth::chiptune
