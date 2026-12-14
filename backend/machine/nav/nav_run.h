// SPDX-License-Identifier: MIT
#pragma once

// Запуск из навигатора: SNA 48K и 128K, Hobeta $C, бейсик с диска A. План - куски
// не длиннее page::kRunChunk (откуда, куда, 7FFD); навигатор копирует их, ставит
// регистры из page::kRunRegs и выходит RETN: адрес запуска - на стеке программы.

#include <cstdint>
#include <cstring>

#include "machine/nav/nav_page.h"

namespace machine::nav {

enum class RunKind : uint8_t { None, Sna48, Sna128, Code };

inline constexpr uint32_t kSnaHead      = 27;
inline constexpr uint32_t kRunHead      = kSnaHead; // читаемое начало файла: заголовок SNA, у Hobeta 17
inline constexpr uint32_t kSna48Bytes   = kSnaHead + 0xc000;
inline constexpr uint32_t kSna128Bytes  = kSna48Bytes + 4 + 5 * 0x4000; // банк 0xC000 не 2 и не 5
inline constexpr uint32_t kSna128Bytes2 = kSna128Bytes + 0x4000;        // банк 0xC000 - 2 или 5: он дважды

// По имени и длине: .SNA длиной 48K или 128K, Hobeta с типом C.
RunKind run_kind(const char* name, uint32_t size);

enum class RunSrc : uint8_t { File, Sysvars, Pc };

struct RunChunk {
    RunSrc from;
    uint32_t src; // File: смещение в файле, Sysvars: в образе
    uint16_t len;
    uint16_t dest;
    uint8_t port; // 7FFD на время куска
};

class RunPlan {
public:
    // head - начало файла (до kRunHead байт), tail - 4 байта за 48K у SNA
    // 128K (PC, 7FFD, TR-DOS), size - длина файла, port_7ffd - последняя
    // запись машины в 7FFD. Ответ - page::Result: Ok, Fail (файл
    // не тот), Locked (7FFD закрыт, а банк или ПЗУ нужно менять).
    page::Result open(RunKind kind, const uint8_t* head, const uint8_t* tail, uint32_t size, uint8_t port_7ffd);
    // Программа name (имя TR-DOS без хвостовых пробелов) с диска в A. Ответ -
    // Ok, Fail (имя не годится), Locked.
    page::Result open_basic(const char* name, uint8_t port_7ffd);
    // План готов с open_basic: файла запуска нет.
    bool basic() const { return line_len_ != 0; }
    void clear() {
        segs_     = 0;
        line_len_ = 0;
        std::memset(regs_, 0, sizeof(regs_));
    }
    int chunks() const;
    RunChunk chunk(int i) const;
    // Данные куска не из файла (образ переменных, адрес запуска) - в dst.
    void fill(const RunChunk& c, uint8_t* dst) const;
    // Регистры - page::kRunRegsBytes байт.
    void regs(uint8_t* out) const;

private:
    struct Seg {
        RunSrc from;
        uint32_t src;
        uint32_t len;
        uint16_t dest;
        uint8_t port;
    };
    static constexpr int kSegs = 10; // SNA 128K: 3 банка, до 6 остальных, адрес запуска

    void add(RunSrc from, uint32_t src, uint32_t len, uint16_t dest, uint8_t port);
    page::Result open_code(const uint8_t* head, uint32_t size, uint8_t port_7ffd);
    page::Result plan_basic_after_reset(uint8_t port_7ffd, uint8_t& port);
    void patch_editor_line(uint8_t* dst) const;
    bool push_pc(uint16_t sp, uint16_t pc, uint8_t port);

    Seg seg_[kSegs]{};
    int segs_                            = 0;
    static constexpr uint32_t kLineBytes = 28; // строка редактора open_basic

    uint8_t regs_[page::kRunRegsBytes]{};
    uint16_t pc_ = 0;
    uint8_t line_[kLineBytes]{};
    uint8_t line_len_ = 0;
};

} // namespace machine::nav
