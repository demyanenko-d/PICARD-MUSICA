// SPDX-License-Identifier: MIT
#pragma once

// Процессор MC68000 для проигрывателей с кодом 68000 (SNDH Atari ST): все
// команды 68000, режимы пользователя и супервизора с двумя стеками,
// исключения и прерывания с уровнями (автовектор или вектор от машины).
// Такты - приближённо: основа команды плюс время адреса по таблице 68000,
// без ожиданий шины. Ошибки адреса и шины не моделируются.
//
// Память - плоская, старший байт первым: адреса ниже ram_bytes - в ram,
// остальные (24 разряда адреса) - через bus. О машине ядро не знает.

#include <cstdint>

namespace soundsinth::cpu {

class M68k {
public:
    // Машина задаёт все поля шины и hook: проверок на nullptr в ядре нет.
    struct Bus {
        void* self                                    = nullptr;
        uint8_t (*read8)(void*, uint32_t addr)        = nullptr;
        void (*write8)(void*, uint32_t addr, uint8_t) = nullptr;
        // Запись слова одним циклом шины: у байта
        // 68000 данные на обеих половинах шины, у слова - каждая своя.
        void (*write16)(void*, uint32_t addr, uint16_t) = nullptr;
        // Вектор прерывания уровня level (машина снимает запрос); 0 -
        // автовектор 24 + level.
        uint32_t (*ack)(void*, uint32_t level) = nullptr;
    };
    static constexpr uint16_t kS = 0x2000, kX = 0x10, kN = 0x08, kZ = 0x04, kV = 0x02, kC = 0x01;
    static constexpr uint16_t kT        = 0x8000; // трассировка
    static constexpr uint16_t kIplMask  = 0x0700; // маска прерываний в SR
    static constexpr uint32_t kIplShift = 8;
    static constexpr uint16_t kSrValid  = 0xa71f; // разряды SR, которые есть у 68000
    static constexpr uint16_t kCcrMask  = 0x1f;
    static constexpr uint32_t kAddrMask = 0xffffff; // шина адреса 24 разряда

    // Сброс: супервизор, маска 7, регистры в ноль; PC и стеки - забота машины.
    void reset();
    // Исполнение до такта until (счёт t). На stop_pc процессор стоит, но
    // принимает прерывания. dead ядро не ставит: ошибки адреса и шины не моделируются.
    void run(uint32_t until);
    // Вызов подпрограммы: на стек - адрес возврата stop_pc, PC = addr.
    void call(uint32_t addr);
    // Запрос прерывания уровня 1-7 (0 - снять).
    void irq(uint32_t level) { ipl = level; }
    void set_sr(uint16_t v);
    uint32_t& sp() { return a[7]; }

    Bus bus;
    uint8_t* ram       = nullptr;
    uint32_t ram_bytes = 0;
    uint32_t stop_pc   = 0xffffffff;
    // Вызывается, когда PC попал в [hook_from, hook_from + hook_span): машина
    // исполняет свою подпрограмму (вызовы TOS) вместо кода. span 0 - нет.
    uint32_t hook_from = 0, hook_span = 0;
    void (*hook)(void* self, uint32_t pc) = nullptr;
    // Запись в ОЗУ по [watch_from, watch_from + watch_span): машина узнаёт о
    // ней до записи (звук DMA догоняет чтение памяти). span 0 - не следить.
    uint32_t watch_from = 0, watch_span = 0;
    void (*watch)(void* self) = nullptr;

    uint32_t t        = 0;
    uint64_t executed = 0; // тактов команд и прерываний, без простоя
    uint32_t d[8] = {}, a[8] = {};
    uint32_t pc  = 0;
    uint16_t sr  = kS | kIplMask;
    uint32_t osp = 0; // стек другого режима (USP в супервизоре, SSP в пользователе)
    uint32_t ipl = 0;
    bool stopped = false; // STOP: ждёт прерывания
    bool dead    = false;
    // Машина просит закончить run после текущей команды: сменилось время
    // следующего события (таймер запущен посреди куска).
    bool yield = false;

    uint8_t r8(uint32_t addr);
    uint16_t r16(uint32_t addr);
    uint32_t r32(uint32_t addr) { return static_cast<uint32_t>(r16(addr)) << 16 | r16(addr + 2u); }
    void w8(uint32_t addr, uint8_t v);
    void w16(uint32_t addr, uint16_t v);
    void w32(uint32_t addr, uint32_t v) {
        w16(addr, static_cast<uint16_t>(v >> 16));
        w16(addr + 2u, static_cast<uint16_t>(v));
    }
    void push32(uint32_t v) {
        a[7] -= 4;
        w32(a[7], v);
    }
    uint32_t pop32() {
        const uint32_t v  = r32(a[7]);
        a[7]             += 4;
        return v;
    }
    // Исключение с вектором n (адрес обработчика - в n * 4).
    void exception(uint32_t n);

private:
    // Место операнда: регистр данных, адреса, память или непосредственное.
    enum class EaKind : uint8_t { Dn, An, Mem, Imm };
    struct Ea {
        EaKind kind;
        uint8_t reg;
        uint32_t addr; // адрес или значение

        static Ea mem(uint32_t at) { return {EaKind::Mem, 0, at}; }
        static Ea imm(uint32_t v) { return {EaKind::Imm, 0, v}; }
    };
    uint16_t fetch16() {
        const uint16_t v  = r16(pc);
        pc               += 2;
        return v;
    }
    uint32_t fetch32() {
        const uint32_t v  = r32(pc);
        pc               += 4;
        return v;
    }
    uint32_t index(uint32_t base);
    Ea ea(uint32_t mode, uint32_t reg, uint32_t size);
    uint32_t get(const Ea& e, uint32_t size);
    void put(const Ea& e, uint32_t size, uint32_t v);
    uint32_t rd(uint32_t addr, uint32_t size);
    void wr(uint32_t addr, uint32_t size, uint32_t v);
    bool cond(uint32_t c) const;
    void flags_logic(uint32_t v, uint32_t size);
    uint32_t add(uint32_t d, uint32_t s, uint32_t size, bool x, bool keep_z);
    uint32_t sub(uint32_t d, uint32_t s, uint32_t size, bool x, bool keep_z, bool store_x);
    // ADD, ADDQ, ADDI; ADDX - с X на входе, Z только сбрасывается.
    uint32_t add_op(uint32_t d, uint32_t s, uint32_t size) { return add(d, s, size, false, false); }
    uint32_t addx_op(uint32_t d, uint32_t s, uint32_t size) { return add(d, s, size, true, true); }
    // SUB, SUBQ, SUBI, NEG; SUBX, NEGX - с X на входе; CMP - X не меняется.
    uint32_t sub_op(uint32_t d, uint32_t s, uint32_t size) { return sub(d, s, size, false, false, true); }
    uint32_t subx_op(uint32_t d, uint32_t s, uint32_t size) { return sub(d, s, size, true, true, true); }
    uint32_t cmp_op(uint32_t d, uint32_t s, uint32_t size) { return sub(d, s, size, false, false, false); }
    uint32_t shift(uint32_t type, bool left, uint32_t v, uint32_t count, uint32_t size);
    uint8_t bcd_add(uint8_t d, uint8_t s);
    uint8_t bcd_sub(uint8_t d, uint8_t s);
    void interrupt();
    void step();
    void line0(uint16_t op);
    void move(uint16_t op);
    void line4(uint16_t op);
    void chk(uint32_t mode, uint32_t reg, uint32_t rx);
    void rte();
    void rtr();
    void ext(uint32_t reg, uint32_t size);
    void movem(uint16_t op, uint32_t mode, uint32_t reg);
    void line5(uint16_t op);
    void line6(uint16_t op);
    void line8c(uint16_t op);
    void line9d(uint16_t op);
    void lineb(uint16_t op);
    void linee(uint16_t op);
};

} // namespace soundsinth::cpu
