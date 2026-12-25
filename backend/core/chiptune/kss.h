// SPDX-License-Identifier: MIT
#pragma once

// KSS (KSCC, KSSX): код Z80 MSX или Sega 8-бит с адресами INIT и PLAY.
// Машина по спецификации KSS и как у GME: Z80 3579545 Гц, PLAY 60 раз
// в секунду, когда процессор свободен (вернулся на 0xFFFF); банки по 8 или
// 16 КБ с 0x8000 (выбор - порт 0xFE и записи в 0x9000 и 0xB000),
// SCC в памяти 0x9800-0x989F. Порты: AY 0xA0/0xA1/0xA2, MSX-MUSIC
// 0x7C/0x7D, MSX-AUDIO 0xC0/0xC1, SN76489 0x7E/0x7F, стерео GG 0x06, FM
// Sega 0xF0/0xF1 - по флагам устройств заголовка.
//
// Длины и песни по умолчанию в KSS нет: играется первая песня, что звучит
// на 2.5-3 с; длина 3 минуты.

#include <cstdint>

#include "util/service.h"

#include "core/chiptune/cmd_sink.h"
#include "core/cpu/z80.h"

namespace soundsinth::chiptune {

class Kss {
public:
    // ОЗУ, страница для записей в ПЗУ банка, неполный последний банк с добивкой нулями.
    static constexpr uint32_t kMemBytes = 65536 + 8192 + 16384;
    // Кадр PLAY: 60 Гц, с флагом PAL (разряд 6, как у libkss) - 50 Гц.
    static constexpr uint32_t kNtscTicks   = 59659; // 3579545 Гц / 60
    static constexpr uint32_t kPalTicks    = 71591; // 3579545 Гц / 50
    static constexpr uint32_t kNtscSamples = 735;   // кадр в отсчётах 44100 Гц
    static constexpr uint32_t kPalSamples  = 882;
    static constexpr uint32_t kSeconds     = 180;
    // Песен в подборе: все номера; дальше первой звучащей подбор не идёт, так
    // что время растёт только у файлов, где младшие песни молчат (у Konami
    // музыка бывает с 0x80 и выше).
    static constexpr uint32_t kTries = 256;

    enum Chip : uint8_t { kAy = 1, kScc = 2, kOpll = 4, kY8950 = 8, kSn = 16 };

    static bool sniff(const uint8_t* d, uint32_t size);
    // mem - kMemBytes байт; song - номер песни (в A при INIT).
    bool open(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t song);
    // Открыть с подбором песни: первая, что звучит на 2.5-3 с; service
    // (может быть nullptr) - обслуживание шины между кадрами подбора.
    bool open_auto(const uint8_t* d, uint32_t size, uint8_t* mem, util::ServiceFn service = nullptr, void* user = nullptr);
    // Открыть заданную песню без подбора (song() - она).
    bool reopen(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t song);
    uint32_t song() const { return song_; }
    void frame(const CmdSink& sink);
    bool done() const { return frame_ >= frames(); }
    uint32_t period_samples() const { return pal_ ? kPalSamples : kNtscSamples; }
    uint32_t rate() const { return pal_ ? 50u : 60u; }
    uint32_t frames() const { return rate() * kSeconds; }
    // Звучит ли сейчас хоть один канал (по записанным регистрам).
    bool audible() const;
    uint32_t first_song() const { return first_song_; }
    uint8_t chips() const { return used_; } // Chip, в которые писали
    // Песню выбрал open_auto: chips() | flagged() этой песни после kProbeFrames
    // кадров - снимок подбора (тот же прогон с открытия); иначе false.
    bool probed(uint8_t& chips_out) const {
        chips_out = probe_chips_;
        return probe_ready_;
    }
    static constexpr uint32_t kProbeFrames = 150;
    // Chip по флагам заголовка: AY и Y8950 у MSX, SN у Sega, FM; SCC - только
    // по записям.
    uint8_t flagged() const;
    bool sega() const { return sega_; }
    bool gg() const { return (flags_ & 0x04) != 0 && sega_; } // разряд 2 у Sega - стерео Game Gear

private:
    static uint8_t in(void* self, uint16_t port);
    static void out(void* self, uint16_t port, uint8_t v);
    static void write(void* self, uint16_t addr, uint8_t v);
    void set_bank(uint32_t logical, uint32_t physical);
    // Команда журнала из n байт в момент текущего такта кадра.
    void emit_bytes(const uint8_t* bytes, uint32_t n, Chip chip);
    uint8_t phase_now() const;
    void emit2(uint8_t a, uint8_t b, Chip chip) {
        const uint8_t bytes[] = {a, b};
        emit_bytes(bytes, 2, chip);
    }
    void emit3(uint8_t a, uint8_t b, uint8_t c, Chip chip) {
        const uint8_t bytes[] = {a, b, c};
        emit_bytes(bytes, 3, chip);
    }
    void emit4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, Chip chip) {
        const uint8_t bytes[] = {a, b, c, d};
        emit_bytes(bytes, 4, chip);
    }
    void scc(uint32_t off, uint8_t v);
    void scc_plus(uint32_t off, uint8_t v);

    const uint8_t* d_     = nullptr;
    uint32_t size_        = 0;
    uint8_t* mem_         = nullptr;
    const uint8_t* banks_ = nullptr;
    uint32_t bank_count_  = 0;
    uint32_t tail_bank_   = ~0u; // номер неполного банка, он в mem_ + kTailBank
    uint32_t bank_bytes_  = 16384;
    uint32_t first_bank_  = 0;
    uint32_t play_        = 0;
    uint32_t first_song_  = 0;
    uint32_t song_        = 0;
    uint8_t flags_        = 0;
    bool sega_            = false;
    bool ram_mode_        = false;
    bool scc_plus_        = false; // SCC+ (Sound Cartridge): разряд 5 регистра 0xBFFE
    bool pal_             = false;
    cpu::Z80 cpu_;
    const CmdSink* sink_ = nullptr;
    uint8_t used_        = 0;
    uint8_t probe_chips_ = 0;
    bool probe_ready_    = false;
    uint8_t ay_reg_      = 0;
    uint8_t ay_[16]      = {};
    uint8_t opll_reg_    = 0;
    uint8_t opll_[64]    = {};
    uint8_t opl_reg_     = 0;
    uint8_t opl_[256]    = {};
    uint8_t scc_[0x90]   = {};
    uint8_t sn_vol_[4]   = {0x0f, 0x0f, 0x0f, 0x0f};
    uint8_t sn_latch_    = 0;
    uint32_t frame_      = 0;
};

} // namespace soundsinth::chiptune
