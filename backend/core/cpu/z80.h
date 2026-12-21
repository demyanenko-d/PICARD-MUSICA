// SPDX-License-Identifier: MIT
#pragma once

// Процессор Z80 для проигрывателей с кодом Z80 (.ay ZXAYEMUL, KSS): все
// команды с недокументированными (IXH, IXL, SLL, DDCB с записью в регистр,
// флаги X и Y), такты без ожиданий памяти. Память - страницами по 8 КБ:
// чтение и запись по указателю страницы, запись в отмеченные страницы
// ещё и в bus.write (банки и регистры чипов в памяти).

#include <cstdint>

namespace soundsinth::cpu {

// Подключение процессора к машине: порты, страницы памяти, точка простоя.
// Сброс процессора его не трогает.
struct Z80Wiring {
    struct Bus {
        void* self                                   = nullptr;
        uint8_t (*in)(void*, uint16_t port)          = nullptr;
        void (*out)(void*, uint16_t port, uint8_t)   = nullptr;
        void (*write)(void*, uint16_t addr, uint8_t) = nullptr; // страницы hook
    };
    static constexpr uint32_t kPageBits = 13, kPages = 8;

    Bus bus;
    uint8_t* rd[kPages] = {};
    uint8_t* wr[kPages] = {}; // nullptr - запись только в bus.write или никуда
    uint8_t hook        = 0;  // бит страницы: запись идёт в bus.write
    // PC, на котором процессор простаивает до конца run (KSS: возврат из
    // INIT и PLAY); 0x10000 - нет.
    uint32_t stop_pc = 0x10000;
};

class Z80 : public Z80Wiring {
public:
    // Сброс: IM 0, прерывания запрещены, PC = 0.
    void reset();
    // Исполнение до такта until (счёт t); HALT досчитывает до until сразу.
    void run(uint32_t until);
    // Запрос INT на window тактов от текущего; шина данных - 0xFF.
    void interrupt(uint32_t window) { int_until = t + window; }

    uint32_t t         = 0;
    uint32_t int_until = 0;
    uint16_t pc = 0, sp = 0, ix = 0, iy = 0;
    uint8_t a = 0, f = 0, b = 0, c = 0, d = 0, e = 0, h = 0, l = 0;
    uint8_t a2 = 0, f2 = 0, b2 = 0, c2 = 0, d2 = 0, e2 = 0, h2 = 0, l2 = 0;
    uint8_t i = 0, r = 0, im = 0; // R - вместе с m1_
    bool iff1 = false, iff2 = false, halted = false;

private:
    uint8_t rb(uint16_t addr) const { return rd[addr >> kPageBits][addr & ((1u << kPageBits) - 1u)]; }
    void wb(uint16_t addr, uint8_t v);
    uint16_t rw(uint16_t addr) const { return static_cast<uint16_t>(rb(addr) | rb(static_cast<uint16_t>(addr + 1)) << 8); }
    void ww(uint16_t addr, uint16_t v);
    uint8_t fetch() { return rb(pc++); }
    uint16_t fetch16();
    void push(uint16_t v);
    uint16_t pop();
    void take_interrupt();
    void step();
    void exec_cb(uint16_t addr, bool indexed, uint8_t op);
    void exec_ed(uint8_t op);
    void block(uint8_t op);
    // Повтор блочной команды (LDIR, CPIR, INIR, OTIR): снова она же, +5 тактов.
    void repeat_if(bool again) {
        if (!again) return;
        pc  = static_cast<uint16_t>(pc - 2);
        t  += 5;
    }
    // Флаги INI/OUTI и их повторов: v - байт, k - сумма для H, C и P.
    uint8_t io_block_flags(uint8_t v, uint32_t k) const;
    uint8_t& reg8(uint32_t n, uint32_t idx);
    // Пара по полю команды: 2 - HL или индексный (Index).
    enum Pair : uint32_t { kBc, kDe, kHlPair, kSp };
    uint16_t& index(uint32_t idx) { return idx == kIx ? ix : iy; }
    uint16_t hl() const { return static_cast<uint16_t>(h << 8 | l); }
    uint16_t bc() const { return static_cast<uint16_t>(b << 8 | c); }
    uint16_t de() const { return static_cast<uint16_t>(d << 8 | e); }
    uint16_t pair(uint32_t n, uint32_t idx) const;
    void set_pair(uint32_t n, uint32_t idx, uint16_t v);
    // Операция АЛУ по разрядам 5-3 команды: ADD ADC SUB SBC AND XOR OR CP.
    enum Alu : uint32_t { kAluAdd, kAluAdc, kAluSub, kAluSbc, kAluAnd, kAluXor, kAluOr, kAluCp };
    void alu(Alu op, uint8_t v);
    uint8_t inc8(uint8_t v);
    uint8_t dec8(uint8_t v);
    uint8_t rot(uint32_t op, uint8_t v);
    bool cond(uint32_t n) const;
    uint16_t add16(uint16_t x, uint16_t y);
    void adc16(uint16_t v);
    void sbc16(uint16_t v);

protected:
    // Наследнику - два пути декодера (exec0 - без префикса, exec - общий с
    // индексным регистром) и скрытое состояние: тест ПК сверяет пути.
    // Индексный регистр команды: префикс DD - IX, FD - IY.
    enum Index : uint32_t { kHl, kIx, kIy };
    void exec0(uint8_t op);
    void exec(uint8_t op, uint32_t idx);

    bool ei_delay_ = false; // команда после EI идёт без прерывания
    // Циклов M1 с последней записи R: R = (r & 0x80) | ((r + m1_) & 0x7F).
    uint32_t m1_ = 0;
};

} // namespace soundsinth::cpu
