// SPDX-License-Identifier: MIT
// Эмуляция DivMMC.

#include "divmmc.h"

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator> // std::size

#include "hardware/structs/timer.h"

#include "platform/log.h"
#include "platform/config_flash.h"

#include "machine/config/rom_areas.h"

#include "bus_setup.h"
// SOUNDSINTH_DIVMMC_TRDOS_TRAP (без него окно 3D00 выпадает молча) и
// SOUNDSINTH_DIVMMC_TRACE. Ключи нужны препроцессору ниже, поэтому явно,
// а не транзитом через divmmc.h.
#include "firmware_config.h"
// ПЗУ конфигуратора настроек; ПЗУ DivMMC прошивает пользователь.
#include "rom_image_config.h"

namespace rp2350::hostlink {
namespace {

// 16 страниц ОЗУ по 8 КБ в SRAM: их читает DMA на каждом цикле памяти; из
// флеша TEST128K роняет машину, из PSRAM машина теряется через несколько
// команд (промахи кэша XIP).
//
// Таблица страниц хранит базу >> 8, значит требуется выравнивание на 256,
// а не на размер банка: внутри банка страницы по 256 байт и так ложатся по
// границе.
constexpr uint32_t kBanks = kPageTabBanks;
// Начало региона 1 (ОЗУ DivMMC, 0x2000-0x3FFF).
constexpr uint16_t kRegion1Base = 0x2000;
// Регионы таблицы страниц: 0x0000-0x1FFF (ПЗУ DivMMC или MAPRAM) и 0x2000-0x3FFF (банк ОЗУ).
constexpr uint32_t kRegionRom = 0;
constexpr uint32_t kRegionRam = 1;
static_assert(kRegionRam + 1u == kPageTabRegions, "DivMMC uses both regions of the page table");
static_assert((kBanks & (kBanks - 1u)) == 0, "the bank number is masked out of port 0xE3");
static_assert(kBanks == std::size(bus_divmmc_ram), "the linker script reserves 16 banks");
constexpr auto& s_ram        = bus_divmmc_ram;
constexpr uint32_t kRamBytes = sizeof(s_ram);

bool s_by_port = false; // CONMEM, бит 7 порта 0xE3
// Подставлено ли: по порту (CONMEM) или по трапу. Трапы выборки ставит
// цепочка DMA без ядра; последнее сработавшее слово - вход или выход - знает
// её канал (rom_emu_trap_entered).
__force_inline bool mapped() {
    return s_by_port || rom_emu_trap_entered();
}
// То же с перечитыванием s_by_port из памяти. Обязательно после ожидания
// цикла и после записи варианта: между чтениями мог сработать трап.
__force_inline bool mapped_reread() {
    std::atomic_signal_fence(std::memory_order_seq_cst);
    return *const_cast<volatile bool*>(&s_by_port) || rom_emu_trap_entered();
}
// Разряды порта 0xE3: CONMEM, MAPRAM; младшие - номер банка.
constexpr uint8_t kE3Conmem = 0x80u;
constexpr uint8_t kE3Mapram = 0x40u;
// Банк, который MAPRAM ставит на 0x0000-0x1FFF и защищает от записи.
constexpr uint8_t kMapramBank = 3;
uint8_t s_bank                = 0;
// MAPRAM - бит 6 порта 0xE3: вместо ПЗУ DivMMC на 0x0000-0x1FFF встаёт
// страница 3, защищённая от записи.
//
// ПЗУ копирует себя в ОЗУ (40 КБ записей в логе) и дальше исполняется
// оттуда; без MAPRAM на 0x0000 отдавался бы исходный образ.
//
// Липкий: по спецификации divIDE снимается только аппаратным сбросом.
bool s_mapram = false;

uint32_t s_remaps = 0; // повторы смены подстановки из порта 0xE3 после вклинившегося трапа

// След переключений DivMMC: память не обнуляется при старте, следующая
// загрузка печатает, что делал esxDOS перед падением машины. Трапы идут
// цепочкой DMA мимо ядра и в след не попадают.
enum class TraceKind : uint8_t { None, Port, Reset, Lost };
#if SOUNDSINTH_DIVMMC_TRACE
// Поле state события - после него.
constexpr uint8_t kTraceBankMask = 0x0fu;
constexpr uint8_t kTraceByPort   = 0x10u;
constexpr uint8_t kTraceByTrap   = 0x20u;
constexpr uint8_t kTraceMapram   = 0x40u;
struct TraceEvent {
    uint32_t t_us;
    uint16_t addr; // значение порта 0xE3
    TraceKind kind;
    uint8_t state; // kTrace*: банк, по порту, по трапу, MAPRAM
};
constexpr uint32_t kTraceMagic = 0x44565454u; // смена раскладки - новый ключ
// 128 событий - последние доли секунды перед остановкой: записей в 0xE3 на
// загрузке образа больше сотни тысяч.
constexpr uint32_t kTraceLen = 128; // степень двойки
struct Trace {
    uint32_t magic;
    uint32_t head;
    TraceEvent ev[kTraceLen];
};
Trace __uninitialized_ram(s_trace);

// После смены подстановки: срок ответа шине к этому моменту уже выдержан.
__force_inline void trace_event(TraceKind kind, uint16_t addr) {
    const uint32_t h = s_trace.head;
    TraceEvent& e    = s_trace.ev[h & (kTraceLen - 1u)];
    e.t_us           = time_us_32();
    e.addr           = addr;
    e.kind           = kind;
    e.state = static_cast<uint8_t>(s_bank | (s_by_port ? kTraceByPort : 0u) | (rom_emu_trap_entered() ? kTraceByTrap : 0u) | (s_mapram ? kTraceMapram : 0u));
    s_trace.head = h + 1u;
}
#else
__force_inline void trace_event(TraceKind, uint16_t) {}
#endif

// Точки входа и окно выхода DivMMC. Один список на установку и на
// самопроверку: точка, добавленная только в одно место, не проверилась бы.
constexpr uint16_t kEnterTraps[] = {0x0000u, 0x0008u, 0x0038u, 0x0066u, 0x04c6u, 0x0562u};
constexpr uint16_t kExitFirst    = 0x1ff8u;
constexpr uint16_t kExitLast     = 0x1fffu;

// Карта трапов цепочки DMA: точки входа и окно выхода - по адресу, окно BDI
// - страницей.
void build_trap_map() {
    rom_emu_trap_clear();
    for (const uint16_t a : kEnterTraps) {
        rom_emu_trap_set(a, kTrapEnter);
    }
    for (uint16_t a = kExitFirst; a <= kExitLast; ++a) {
        rom_emu_trap_set(a, kTrapExit);
    }
#if SOUNDSINTH_DIVMMC_TRDOS_TRAP
    // Всё окно 3D00-3DFF, а не две точки входа TR-DOS, как у divIDE:
    // betadisk.sys может поставить обработчики где угодно в окне. Вход при
    // стоящей подстановке кладёт тот же вариант.
    rom_emu_trap_set(static_cast<uint16_t>(kBdiWindow), kTrapEnter);
#endif

    // Самопроверка двухуровневой раскладки: ошибка индекса - panic на
    // загрузке, а не неверная выборка у машины.
    uint32_t enter = 0u;
    for (const uint16_t a : kEnterTraps) {
        const uint32_t v = rom_emu_trap_resolve(a);
        if (v == 0u) panic("divmmc: enter trap 0x%04x lost in the two-level map", static_cast<unsigned>(a));
        if (enter == 0u) {
            enter = v;
        } else if (v != enter) {
            panic("divmmc: enter trap 0x%04x resolves elsewhere", static_cast<unsigned>(a));
        }
    }
    for (uint16_t a = kExitFirst; a <= kExitLast; ++a) {
        const uint32_t v = rom_emu_trap_resolve(a);
        if (v == 0u) panic("divmmc: exit trap 0x%04x lost in the two-level map", static_cast<unsigned>(a));
        if (v == enter) panic("divmmc: exit trap 0x%04x resolves to the enter word", static_cast<unsigned>(a));
    }
#if SOUNDSINTH_DIVMMC_TRDOS_TRAP
    // Окно BDI - через карту страниц: тот же вход, что у точек выше.
    if (rom_emu_trap_resolve(static_cast<uint16_t>(kBdiWindow)) != enter) {
        panic("divmmc: BDI window 0x%04x does not resolve to the enter word", static_cast<unsigned>(kBdiWindow));
    }
#endif
    // Где трапа нет, путь обязан давать ноль. 0x07F8 совпадает с окном
    // выхода по разрядам A0..A10.
    for (const uint16_t a : {0x0001u, 0x0007u, 0x0100u, 0x07f8u, 0x0ff8u, 0x1000u, 0x1ff7u}) {
        if (rom_emu_trap_resolve(a) != 0u) {
            panic("divmmc: 0x%04x traps though it must not", static_cast<unsigned>(a));
        }
    }
}

// Порт DivMMC. При OUT (n),A младший байт адреса - n, при OUT (C),A -
// регистр C: искать в младшем байте.
constexpr uint8_t kPortDivMmc = 0xe3;

// Копия образа ПЗУ в SRAM (оригинал - константа во флеше): цепочка DMA
// отвечает из SRAM, из флеша машина падает. Выравнивание на 256 байт
// обязательно: таблица страниц хранит базу >> 8.
//
// Возврат из ПЗУ машины по 0x3DFD (прошивка DivMMC по 0x0CD2 кладёт адрес
// 3DFD в стек и уходит в ПЗУ машины) попадает на наш C9 в том же цикле:
// M1 - разряд индекса таблицы страниц, выборка команды в окне 3D00-3DFF
// идёт из нашей памяти, чтение данных - из ПЗУ машины.
alignas(256) SOUNDSINTH_BUSMEM("rom") uint8_t s_rom[kZ80BankBytes];

// Из флеша читается один memcpy, когда машина стоит в сбросе. В режиме
// конфигуратора берётся другой образ: механизм подстановки тот же, ПЗУ
// другое.
// Без прошитого ПЗУ DivMMC подстановка не включается вовсе.
void build_rom() {
    static_assert(platform::rom_area_bytes(platform::RomArea::Divmmc) == sizeof(s_rom), "the DivMMC ROM area is one Z80 bank");
    const uint8_t* const image = config_rom_enabled() ? kConfigRom : machine::config::rom_image(platform::RomArea::Divmmc);
    if (image != nullptr) std::memcpy(s_rom, image, sizeof(s_rom));
}

// Номер варианта таблицы - всё состояние DivMMC одним числом:
//
//   2b+1        подстановки нет,   банк b
//   2b          подставлены,       банк b, в регионе 0 образ ПЗУ
//   2(b+16)     подставлены,       банк b, MAPRAM: в регионе 0 банк 3
//
// Чётность - ROM_BLK_N: детектор выводит младший разряд базы варианта на
// пин, и ПЗУ машины гаснет и включается в начале того же цикла, с которого
// действует вариант.
//
// Номер считается, а не хранится: на горячем пути меняется только он,
// одним словом в очередь детектора.
// Подстановки нет, банк bank.
constexpr uint32_t variant_unmapped(uint32_t bank) {
    return 2u * bank + 1u;
}
// Подставлено, банк bank; mapram - на 0x0000-0x1FFF банк 3 вместо образа ПЗУ.
constexpr uint32_t variant_mapped(bool mapram, uint32_t bank) {
    return 2u * (mapram ? kBanks + bank : bank);
}
static_assert(variant_mapped(true, kBanks - 1u) < kPageTabVariants, "the variant layout");
static_assert(variant_unmapped(kBanks - 1u) < kPageTabVariants, "the variant layout");
// Нечётные варианты старше 2 * kBanks - дыры с картами трапов: выбор такого
// отдал бы детектору чужие слова как записи страниц.
static_assert(!pagetab_is_hole(variant_unmapped(kBanks - 1u)) && !pagetab_is_hole(variant_mapped(true, kBanks - 1u)),
              "a DivMMC variant falls into a page table hole");
static_assert(variant_unmapped(0) % 2u == 1u && variant_mapped(false, 0) % 2u == 0u && variant_mapped(true, 0) % 2u == 0u,
              "the parity of the variant is ROM_BLK_N");

// Каждый вариант, кроме дыр, получает одна из трёх форм build_pagetabs:
// других записей таблица не получает, а нулевая запись .busmem - ROM_BLK_N
// = 0, погашенное ПЗУ машины.
constexpr bool variants_cover_pagetabs() {
    bool got[kPageTabVariants] = {};
    for (uint32_t b = 0; b < kBanks; ++b) {
        got[variant_unmapped(b)] = got[variant_mapped(false, b)] = got[variant_mapped(true, b)] = true;
    }
    for (uint32_t v = 0; v < kPageTabVariants; ++v) {
        if (!got[v] && !pagetab_is_hole(v)) return false;
    }
    return true;
}
static_assert(variants_cover_pagetabs(), "build_pagetabs leaves a page table variant unfilled");

// Ветка раньше чтения s_mapram: так обработчики шины короче на команды.
__force_inline uint32_t pagetab_variant(bool on) {
    if (!on) return variant_unmapped(s_bank);
    return variant_mapped(s_mapram, s_bank);
}

// Слова, которые кладут трапы: вход - подстановка с текущими банком и
// MAPRAM; выход - снятие, но CONMEM держит подстановку и после него.
void __not_in_flash_func(update_trap_variants)() {
    const uint32_t on = variant_mapped(s_mapram, s_bank);
    rom_emu_trap_variants(on, s_by_port ? on : variant_unmapped(s_bank));
}

// Заполнить все варианты. Один раз, при сбросе; в работе меняется только
// номер варианта.
void build_pagetabs() {
    for (uint32_t b = 0; b < kBanks; ++b) {
        // Подстановки нет: всё машине, кроме выборки из окна BDI 0x3D00-0x3DFF.
        // Окно в регионе 1, поэтому и этот вариант зависит от банка.
        for (uint32_t r = 0; r < kPageTabRegions; ++r) {
            rom_emu_fill_pages(variant_unmapped(b), r, nullptr);
        }
#if SOUNDSINTH_DIVMMC_TRDOS_TRAP
        rom_emu_set_fetch_page(variant_unmapped(b), kBdiWindow >> 8, &s_ram[b][kBdiWindow - kRegion1Base]);
#endif

        // --- Подставлены ---
        for (uint32_t m = 0; m < 2u; ++m) {
            const bool mapram = m != 0u;
            const uint32_t v  = variant_mapped(mapram, b);
            rom_emu_fill_pages(v, kRegionRom, mapram ? static_cast<const void*>(&s_ram[kMapramBank][0]) : static_cast<const void*>(s_rom));
            rom_emu_fill_pages(v, kRegionRam, &s_ram[b][0]);
        }
    }
}

void __not_in_flash_func(apply_mapping)() {
    const bool on = mapped();

    // Со следующего цикла памяти.
    wait_memory_read_end();

    // Смена подстановки - смена варианта таблицы, одна запись в FIFO
    // детектора. ПЗУ машины он гасит и включает сам, по чётности варианта.
    // Линия NMI не трогается: её подаёт кнопка.
    rom_emu_select_pages(pagetab_variant(on));
}

// Смена подстановки из порта 0xE3. Трап может сменить её посреди: выход
// esxDOS пишет 0xE3 и через ~21 такт выбирает 1FFA. Поэтому состояние
// читается после ожидания и перечитывается после записи варианта; иначе ПЗУ
// машины осталось бы погашенным до следующего трапа входа.
void __not_in_flash_func(apply_mapping_from_port)(bool bank_only) {
    // Меняется только банк - без ожидания: 0x0000-0x1FFF у вариантов группы
    // одна, а чтение 0x2000-0x3FFF следующей командой (out (e3),a / ld a,(hl))
    // обязано видеть новый банк через ~1 мкс, ожидание съело бы половину.
    if (!bank_only) wait_memory_read_end();
    bool on = mapped_reread();
    rom_emu_select_pages(pagetab_variant(on));
    for (;;) {
        const bool now = mapped_reread();
        if (now == on) return;
        on = now;
        ++s_remaps;
        rom_emu_select_pages(pagetab_variant(on));
    }
}

} // namespace

void divmmc_reset() {
    build_trap_map();
    build_rom();

    std::memset(s_ram, 0, kRamBytes);
    build_pagetabs();
    // В конфигураторе CONMEM взведён с самого начала: машина обязана
    // стартовать в наше ПЗУ, а не ждать трапа выборки.
    s_by_port = config_rom_enabled();
    rom_emu_trap_reset_state();
    s_bank   = 0;
    s_mapram = false;
    update_trap_variants();
    apply_mapping();
    trace_event(TraceKind::Reset, 0);
}

void __not_in_flash_func(divmmc_on_bus_write)(uint32_t raw) {
    const uint16_t addr = addr_of(raw);
    const uint8_t data  = data_of(raw);

    // Запись в память или в порт различает разряд IORQ в слове (bus_wr
    // снимает весь порт ввода). Записи в память приходят только ниже 0x4000:
    // ОЗУ машины автомат отсекает по A14/A15, остаётся около трёх тысяч в
    // секунду.
    if (is_memory_write(raw)) {
        // Подстановка берётся из s_by_port и трапа на момент разбора, а не
        // из захваченного слова. Трап может переключить её между циклом
        // записи и разбором.
        // Банк упорядочен с записями: 0xE3 идёт через эту же очередь.
        if (!mapped()) return;
        if (addr < kRegion1Base) return;
        // MAPRAM защищает свой банк и в регионе 1.
        if (s_mapram && s_bank == kMapramBank) return;
        s_ram[s_bank][addr - kRegion1Base] = data;
        return;
    }

    // Чужой порт, и порты карт тоже, - общему разбору портов. Только в ветке
    // портов: запись в память с тем же младшим байтом (0x20E7) иначе ушла
    // бы эмулятору карты как байт SPI.
    const uint8_t port = port_of(raw);
    if (port != kPortDivMmc) {
        dispatch_port_write(port, data);
        return;
    }

    // Бит 7 - CONMEM, младшие четыре - номер страницы, бит 6 - MAPRAM
    // (липкий).
    const bool was_on     = mapped();
    const bool was_mapram = s_mapram;
    s_by_port             = (data & kE3Conmem) != 0u;
    if ((data & kE3Mapram) != 0u) s_mapram = true; // липкий
    s_bank = static_cast<uint8_t>(data & (kBanks - 1u));
    // Сначала слова трапов: трап, сработавший после этой строки, кладёт уже
    // новый банк.
    update_trap_variants();
    // Таблицы не трогаются: всё состояние - номер варианта, смена - одно
    // слово в очередь детектора.
    // Подстановка и MAPRAM те же - меняется только банк, ждать конца цикла
    // не надо.
    const bool bank_only = mapped() == was_on && s_mapram == was_mapram;
    apply_mapping_from_port(bank_only);
    trace_event(TraceKind::Port, data);
}

#if SOUNDSINTH_DIVMMC_TRACE
// Из bus_wr_isr (SRAM), на RXSTALL.
void __not_in_flash_func(divmmc_note_lost)(uint32_t drained) {
    trace_event(TraceKind::Lost, static_cast<uint16_t>(drained));
}
#endif

void divmmc_log_stats() {
    // divmmc: подстановка (1 - ПЗУ машины закрыто), банк, адрес записи
    // таблицы последнего чтения памяти ниже 0x4000. Без эмуляции ПЗУ этих
    // чисел нет.
    if (rom_emu_enabled()) {
        debug_logf("divmmc: mapped %d, bank %u | fetch %08" PRIX32 " | E3 repeats %" PRIu32 " | queue peak %" PRIu32 "\n", static_cast<int>(mapped()),
                   static_cast<unsigned>(s_bank), last_memory_read_ptr(), s_remaps, bus_wr_peak());
    }
}

#if SOUNDSINTH_DIVMMC_TRACE
void divmmc_trace_report() {
    static constexpr const char* kKindNames[] = {"?", "port E3", "reset", "LOST"};
    if (s_trace.magic == kTraceMagic) {
        const uint32_t head = s_trace.head;
        const uint32_t n    = head < kTraceLen ? head : kTraceLen;
        std::printf("divmmc: trace from the previous run - events %lu, printing the last %lu\n", static_cast<unsigned long>(head),
                    static_cast<unsigned long>(n));
        const uint32_t last_t = n ? s_trace.ev[(head - 1u) & (kTraceLen - 1u)].t_us : 0u;
        for (uint32_t i = head - n; i != head; ++i) {
            const TraceEvent& e = s_trace.ev[i & (kTraceLen - 1u)];
            const uint8_t k     = static_cast<uint8_t>(e.kind);
            std::printf("  -%lu ms %s %04X | bank %u%s%s%s\n", static_cast<unsigned long>((last_t - e.t_us) / 1000u),
                        k < std::size(kKindNames) ? kKindNames[k] : "?", static_cast<unsigned>(e.addr), static_cast<unsigned>(e.state & kTraceBankMask),
                        (e.state & kTraceByPort) ? " by port" : "", (e.state & kTraceByTrap) ? " by trap" : "", (e.state & kTraceMapram) ? " MAPRAM" : "");
        }
    }
    s_trace.magic = kTraceMagic;
    s_trace.head  = 0;
}
#endif

// Страница настроек - банк 0: конфигуратор его не переключает, и первый
// банк виден машине сразу после сброса.
uint8_t* config_rom_page() {
    return &s_ram[0][0];
}

uint32_t config_rom_page_bytes() {
    return sizeof(s_ram[0]);
}

// Своё ПЗУ Пентагона - банки 0-7 ОЗУ DivMMC: без DivMMC они не заняты.
// Границу 64 КБ проверяет компоновщик.
uint8_t* pentagon_rom_block() {
    static_assert(kRamBytes == 2u * kPentagonRomBytes, "the ROM block is banks 0-7, BDI code is banks 8-15");
    return &s_ram[0][0];
}

} // namespace rp2350::hostlink
