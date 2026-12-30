// SPDX-License-Identifier: MIT
#pragma once

// Процессор NMOS 6502 для проигрывателей с его кодом: SAP (Atari XL/XE),
// NSF (NES, без десятичного режима), SID (C64: 6510 - тот же набор команд,
// порт 0000-0001 - забота машины). Документированные команды и устойчивые
// недокументированные (LAX, SAX, DCP, ISC, SLO, RLA, SRE, RRA, ANC, ALR,
// ARR, SBX, NOP), нестабильные SHA, SHX, SHY, TAS, десятичный режим NMOS,
// такты с добавкой за переход страницы и за переход по условию.
// Память - плоские 64 КБ; страницы [io_first, io_first + io_pages) идут
// через bus (регистры чипов, таймеры); машина может менять окно на ходу
// (банки C64). О машине ядро не знает ничего.

#include <cstdint>

namespace soundsinth::cpu {

class M6502 {
public:
    struct Bus {
        void* self                                   = nullptr;
        uint8_t (*read)(void*, uint16_t addr)        = nullptr;
        void (*write)(void*, uint16_t addr, uint8_t) = nullptr;
    };
    static constexpr uint8_t kC = 0x01, kZ = 0x02, kI = 0x04, kD = 0x08, kB = 0x10, kU = 0x20, kV = 0x40, kN = 0x80;

    // Сброс регистров: I = 1, S = 0xFF; PC не трогает.
    void reset();
    // Исполнение до такта until (счёт t). На stop_pc процессор стоит до
    // конца run (при stop_idles = false - выход сразу, такты не идут); KIL
    // (x2, кроме 82, A2, C2, E2) - стоит до конца run, до reset.
    void run(uint32_t until);
    // Из bus: закончить текущий run к такту at (записью сдвинут ближайший
    // таймер машины).
    void stop_at(uint32_t at) {
        if (at < end_) end_ = at;
    }
    // Вызов подпрограммы: на стек - адрес возврата на stop_pc, PC = addr.
    void call(uint16_t addr);
    // Прерывания: регистры на стек, переход по вектору FFFA (NMI) или FFFE.
    void nmi();
    void irq();

    Bus bus;
    uint8_t* mem = nullptr; // 64 КБ: ОЗУ и запись
    // Чтение: окна по 4 КБ, банк машины - указателем, без копирования. Нулевая
    // страница и стек - всегда в mem.
    static constexpr uint32_t kWindow = 4096;
    const uint8_t* window[16]         = {};
    void set_mem(uint8_t* m) {
        mem = m;
        for (uint32_t i = 0; i < 16; ++i) {
            window[i] = m + i * kWindow;
        }
    }
    uint8_t io_first = 0;
    uint8_t io_pages = 0;
    // Окно, через которое идут команды из регистров; nullptr - их там нет.
    uint8_t* io_code = nullptr;
    // Страницы с этой - ПЗУ: чтение из mem, запись - через bus. 0x100 - нет.
    uint16_t rom_first = 0x100;
    // false - у 2A03 флаг D на сложение и вычитание не влияет.
    bool decimal = true;
    // Порт 6510: запись в 0000-0001 идёт в память и через bus.
    bool port        = false;
    uint32_t stop_pc = 0x10000; // 0x10000 - нет
    bool stop_idles  = true;
    bool irq_line    = false; // уровень IRQ: при I = 0 вход перед командой

    uint32_t t  = 0;
    uint16_t pc = 0;
    uint8_t a = 0, x = 0, y = 0, s = 0xff, p = kI | kU;
    bool jammed = false;

private:
    uint32_t end_ = 0; // конец run

    bool io(uint16_t addr) const { return static_cast<uint8_t>((addr >> 8) - io_first) < io_pages; }
    uint8_t rb(uint16_t addr) { return io(addr) ? bus.read(bus.self, addr) : window[addr / kWindow][addr % kWindow]; }
    void wb(uint16_t addr, uint8_t v);
    uint8_t fetch() {
        const uint16_t at = pc++;
        return window[at / kWindow][at % kWindow];
    }
    uint16_t fetch16();
    void push(uint8_t v) { mem[0x100u | s--] = v; }
    uint8_t pull() { return mem[0x100u | ++s]; }
    void push16(uint16_t v) {
        push(static_cast<uint8_t>(v >> 8));
        push(static_cast<uint8_t>(v));
    }
    uint16_t pull16() {
        const uint8_t lo = pull();
        return static_cast<uint16_t>(lo | pull() << 8);
    }
    void nz(uint8_t v) { p = static_cast<uint8_t>((p & ~(kN | kZ)) | (v & kN) | (v == 0 ? kZ : 0)); }
    void jump(uint16_t to);
    void fetch_io();
    uint8_t rmw(uint16_t addr);
    void interrupt(uint16_t vector, bool brk);
    void step();
    void adc(uint8_t v);
    void sbc(uint8_t v);
    void cmp(uint8_t r, uint8_t v);
    uint8_t asl(uint8_t v);
    uint8_t lsr(uint8_t v);
    uint8_t rol(uint8_t v);
    uint8_t ror(uint8_t v);
    void branch(bool take);
    void delay();
};

} // namespace soundsinth::cpu
