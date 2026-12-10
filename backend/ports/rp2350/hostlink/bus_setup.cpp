// SPDX-License-Identifier: MIT
// Монтаж шины: раздача автоматов PIO, цепочки DMA, прерывания.

#include "bus_setup.h"

#include <cinttypes>
#include <cstring>
#include <iterator> // std::size

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/m33.h"
#include "pico.h"

#include "platform/log.h"

#include "divmmc.h"
// Порядок программ PIO во флеше - порядок этих строк.
#include "ports.pio.h"
#include "memory.pio.h"
#include "trap_join.pio.h"
#include "reset_watch.pio.h"
#include "trdos.pio.h"
#include "pentagon.pio.h"
// Только для счёта команд ниже: программа звука грузится в i2s_sink.
#include "i2s_pio.pio.h"

namespace rp2350::hostlink {

// Память команд PIO - 32 на блок. Лишняя команда даёт panic в
// pio_add_program, и не на загрузке: i2s_out грузится последним, на
// первом треке, и только в части режимов. Счёт - по режимам и блокам.
template <size_t... N>
constexpr size_t pio_words([[maybe_unused]] const uint16_t (&... p)[N]) {
    return (N + ... + 0u);
}
inline constexpr size_t kPioWords = 32;
// DivMMC: pio0 - сборка адреса ПЗУ и трапы; pio1 - захват записей, детектор
// портов, ответчик; pio2 - склейщики трапов и портов и звук.
static_assert(pio_words(rom_detect_program_instructions, rom_join_program_instructions, rom_trap_program_instructions) <= kPioWords,
              "PIO0 instruction memory overflows in the DivMMC mode");
static_assert(pio_words(bus_wr_program_instructions, port_detect_program_instructions, rom_serve_program_instructions) <= kPioWords,
              "PIO1 instruction memory overflows in the DivMMC mode");
// Без DivMMC: pio1 - захват записей без ветки памяти, детектор портов с
// выбором таблицы по DOS, ответчик.
static_assert(pio_words(bus_wr_ports_program_instructions, port_detect_dos_program_instructions, rom_serve_program_instructions) <= kPioWords,
              "PIO1 instruction memory overflows without DivMMC");
// Флаги блока pio0 у TR-DOS и своего ПЗУ одни: DOS читают port_detect_dos и
// dos_drive, ПЗУ 48 ставят ядро (TR-DOS) и paging_filter (своё ПЗУ).
static_assert(TRDOS_IRQ_DOS == IRQ_DOS && TRDOS_IRQ_ROM48 == IRQ_ROM48, "TR-DOS and the Pentagon ROM keep DOS and ROM 48 in different flags");
static_assert(PENTAGON_IRQ_ROM48 == TRDOS_IRQ_ROM48, "paging_filter and the TR-DOS core set ROM 48 in different flags");
static_assert(pio_words(trap_join_program_instructions, trap_route_program_instructions, port_join_program_instructions, i2s_out_program_instructions) <=
                  kPioWords,
              "PIO2 instruction memory overflows in the DivMMC mode");
// TR-DOS: pio0 - отдача ПЗУ навигатора и отметка выборки; pio1 - захват
// записей с веткой памяти (окно ОЗУ навигатора), детектор портов с выбором
// таблицы по DOS, ответчик; pio2 - склейщик портов с удержанием чтения,
// решатель DOS, вывод DOS_N и звук.
static_assert(pio_words(trdos_nav_program_instructions, trdos_fetch_program_instructions) <= kPioWords, "PIO0 instruction memory overflows in the TR-DOS mode");
static_assert(pio_words(bus_wr_program_instructions, port_detect_dos_program_instructions, rom_serve_program_instructions) <= kPioWords,
              "PIO1 instruction memory overflows in the TR-DOS mode");
static_assert(pio_words(port_join_hold_program_instructions, trdos_gate_program_instructions, dos_drive_program_instructions, i2s_out_program_instructions) <=
                  kPioWords,
              "PIO2 instruction memory overflows in the TR-DOS mode");
// Своё ПЗУ Пентагона: pio0 - отдача и вход в DOS; pio2 - склейщик портов,
// вывод DOS_N и звук. reset_watch нет: сброс ловит счётчик M1 на PWM.
static_assert(pio_words(pentagon_rom_program_instructions, dos_enter_program_instructions) <= kPioWords,
              "PIO0 instruction memory overflows in the Pentagon ROM mode");
static_assert(pio_words(port_join_program_instructions, paging_filter_program_instructions, dos_drive_program_instructions, i2s_out_program_instructions) <=
                  kPioWords,
              "PIO2 instruction memory overflows in the Pentagon ROM mode");

// Номера управляющих линий зашиты в wait gpio программ PIO: смена пина
// должна ломать сборку, а не шину.
static_assert(PIN_M1_N == Z80_M1_N_GPIO && PIN_WR_N == Z80_WR_N_GPIO && PIN_RD_N == Z80_RD_N_GPIO && PIN_IORQ_N == Z80_IORQ_N_GPIO &&
                  PIN_MREQ_N == Z80_MREQ_N_GPIO,
              "the Z80 line numbers disagree with the wait gpio in ports.pio and memory.pio");
static_assert(PIN_M1_N == TRDOS_Z80_M1_N_GPIO && PIN_WR_N == TRDOS_Z80_WR_N_GPIO && PIN_RD_N == TRDOS_Z80_RD_N_GPIO && PIN_MREQ_N == TRDOS_Z80_MREQ_N_GPIO,
              "the Z80 line numbers disagree with the wait gpio in trdos.pio");
static_assert(PIN_M1_N == PENTAGON_Z80_M1_N_GPIO && PIN_WR_N == PENTAGON_Z80_WR_N_GPIO && PIN_RD_N == PENTAGON_Z80_RD_N_GPIO &&
                  PIN_MREQ_N == PENTAGON_Z80_MREQ_N_GPIO,
              "the Z80 line numbers disagree with the wait gpio in pentagon.pio");
// Сдвиги снимков пинов в rom_detect и bus_wr считаются от A0 и A8.
static_assert(PIN_A0 == A0_GPIO && PIN_A8 == A8_GPIO, "the address pins disagree with A0_GPIO and A8_GPIO in ports.pio and memory.pio");
// Окно выводов блока, который ведёт DOS_N, - 16..47.
static_assert(PIN_DOS_N >= 16u && PIN_DOS_N <= 47u, "DOS_N is outside the pin window of the audio block");

// --- Общее для всех режимов: пины и каналы DMA ---
//
// Электрика шины одна на все режимы.

namespace {

// Управляющие сигналы (M1_N..MREQ_N) и адресная шина A0..A15 явно
// переводятся в SIO-входы без подтяжек до настройки PIO. Без этого пины
// остаются в произвольном состоянии после сброса, PIO ловит рваный цикл на
// старте и замолкает - плата не отвечает хосту. PIO читает их через
// границу блока: для входа пин не обязан принадлежать этому PIO. Подтяжки
// нужных линий ставит вызывающий.
void bus_inputs_to_sio() {
    for (uint pin = PIN_M1_N; pin <= PIN_MREQ_N; ++pin) {
        gpio_init(pin);
        gpio_set_function(pin, GPIO_FUNC_SIO);
        gpio_set_dir(pin, GPIO_IN);
        gpio_disable_pulls(pin);
    }
    for (uint pin = PIN_A0; pin < PIN_A0 + ADDR_LINES; ++pin) {
        gpio_init(pin);
        gpio_set_function(pin, GPIO_FUNC_SIO);
        gpio_set_dir(pin, GPIO_IN);
        gpio_disable_pulls(pin);
    }
}

// D0..D7 отдаются блоку, который выставляет байт, пока входами.
//
// Ток 12 мА и быстрый фронт, и у OE_N: с умолчанием (4 мА, медленный) уровень
// не успевает к защёлкиванию, и Z80 изредка берёт 0xFF.
void data_pins_to_pio(PIO pio) {
    for (uint pin = PIN_D0; pin < PIN_D0 + DATA_LINES; ++pin) {
        pio_gpio_init(pio, pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_set_drive_strength(pin, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_slew_rate(pin, GPIO_SLEW_RATE_FAST);
    }
    gpio_set_drive_strength(PIN_BUFF_OE_N, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_slew_rate(PIN_BUFF_OE_N, GPIO_SLEW_RATE_FAST);
}

// Передача OE_N от SIO к PIO без глитча: иначе в момент передачи pindir
// PIO на мгновение вход, OE_N плавает и может открыть буфер данных на шину
// при старте. Звать, когда OE_N - выход SIO в единице.
//
// 1. Выходной регистр side-set PIO - значение из side_set (кодировка
//    side-set своя у каждой программы), пока пин ещё SIO.
// 2. PINDIR[OE_N] = выход, пока пин ещё SIO.
// 3. Только теперь пин передаётся PIO: уровень из шага 1 без глитча.
void oe_handoff(PIO pio, uint sm, uint side_set) {
    pio_sm_exec_wait_blocking(pio, sm, pio_encode_nop() | side_set);
    pio_sm_set_pindirs_with_mask(pio, sm, (1u << PIN_BUFF_OE_N), (1u << PIN_BUFF_OE_N) | (0xffu << PIN_D0));
    pio_gpio_init(pio, PIN_BUFF_OE_N);
}

// Выдающий канал цепочки: DREQ нет (его запускает цепочка или запись в
// триггерный регистр), сам на себя - без цепочки. Высокий приоритет: каналы
// шины в критическом окне ответа Z80 (нет /WAIT, срок около 825 нс), а
// движок DMA делят с каналами I2S, которые льют непрерывно. У звука есть
// буферизация, у шины нет.
void setup_data_channel(uint ch, volatile void* txf, dma_channel_transfer_size_t data_size) {
    dma_channel_config_t dc = dma_channel_get_default_config(ch);
    channel_config_set_dreq(&dc, DREQ_FORCE);
    channel_config_set_high_priority(&dc, true);
    channel_config_set_read_increment(&dc, false);
    channel_config_set_write_increment(&dc, false);
    channel_config_set_transfer_data_size(&dc, data_size);
    channel_config_set_chain_to(&dc, ch);
    dma_channel_configure(ch, &dc, txf, nullptr, 1, false);
}

// Пара каналов, адресный и выдающий. Адресный по DREQ автомата читает из
// его RX FIFO адрес записи таблицы и пишет его выдающему; сам перевзводится
// (TRIGGER_SELF). Выдающий стоит до следующего запуска, иначе он выстрелил
// бы вторым словом по отработанному read_addr, и получатель уехал бы на
// цикл вперёд.
//
// Выдающего запускает сама запись адреса в его al3_read_addr_trig. Ноль в
// триггерный регистр канал не запускает, но в read_addr записывается.
void setup_addr_channel(uint ch_addr, volatile void* dest, const volatile void* rxf, uint dreq) {
    dma_channel_config_t dc = dma_channel_get_default_config(ch_addr);
    channel_config_set_dreq(&dc, dreq);
    channel_config_set_high_priority(&dc, true);
    channel_config_set_read_increment(&dc, false);
    channel_config_set_write_increment(&dc, false);
    channel_config_set_transfer_data_size(&dc, DMA_SIZE_32);
    dma_channel_configure(ch_addr, &dc, dest, rxf, dma_encode_transfer_count_with_self_trigger(1), false);
}

// Канал "очередь одного автомата -> очередь другого". Перевзводится сам:
// получателей у него нет, а работает он всю жизнь платы.
void setup_fifo_channel(uint ch, volatile void* txf, const volatile void* rxf, uint dreq) {
    dma_channel_config_t dc = dma_channel_get_default_config(ch);
    channel_config_set_dreq(&dc, dreq);
    channel_config_set_read_increment(&dc, false);
    channel_config_set_write_increment(&dc, false);
    channel_config_set_transfer_data_size(&dc, DMA_SIZE_32);
    dma_channel_configure(ch, &dc, txf, rxf, dma_encode_transfer_count_with_self_trigger(1), false);
    dma_channel_start(ch);
}

void setup_chain(uint ch_addr, uint ch_data, const volatile void* rxf, volatile void* txf, uint dreq, dma_channel_transfer_size_t data_size) {
    setup_addr_channel(ch_addr, &dma_hw->ch[ch_data].al3_read_addr_trig, rxf, dreq);
    setup_data_channel(ch_data, txf, data_size);
    dma_channel_start(ch_addr);
}

// DMA выше обоих ядер на шинной матрице: high_priority каналов решает только
// очередь внутри DMA, к SRAM движок идёт по кругу с ядрами. У ядер срока нет,
// у цепочки шины - 570-825 нс без /WAIT.
void dma_over_cores() {
    bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_R_BITS | BUSCTRL_BUS_PRIORITY_DMA_W_BITS;
}

// --- Эмуляция ПЗУ ---

// Части подъёма: RomEmulation - с чтением памяти (подтяжка MREQ, ветка
// памяти bus_wr, канал выдачи байта у чтения памяти), PortsOnly - без него.
enum class BringUp : uint8_t { RomEmulation, PortsOnly };

// PortsOnly - ещё подтяжки линий цикла порта.
void setup_gpio(BringUp mode) {
    bus_inputs_to_sio();

    gpio_pull_up(PIN_RD_N);
    if (mode == BringUp::PortsOnly) {
        gpio_pull_up(PIN_IORQ_N);
        gpio_pull_up(PIN_WR_N);
    } else {
        gpio_pull_up(PIN_MREQ_N);
    }

    // OE_N - SIO в единице, пока автомат не настроен; передача пина PIO -
    // oe_handoff в rom_emu_init.
    gpio_init(PIN_BUFF_OE_N);
    gpio_put(PIN_BUFF_OE_N, 1);
    gpio_set_dir(PIN_BUFF_OE_N, GPIO_OUT);

    data_pins_to_pio(PIO_SERVE);
}

} // namespace

namespace {

// RomEmulation - ловить и записи в память ниже 0x4000. PortsOnly - ветка
// памяти заменяется переходом к концу цикла: записи в ОЗУ машины
// прерывания не будят. Будит ядро у первого непустая очередь, у второго
// флаг IRQ 0.
void setup_bus_wr(BringUp mode) {
    // Счётчик тактов DWT этого ядра - замер худшего прохода bus_wr_isr.
    // Отладчик не нужен: TRCENA открывает блок DWT и без C_DEBUGEN.
    m33_hw->demcr    |= M33_DEMCR_TRCENA_BITS;
    m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS;

    pio_sm_claim(PIO_WATCH, SM_BUS_WRITE);
    auto wake = pis_interrupt0;
    if (mode == BringUp::PortsOnly) {
        bus_wr_ports_program_init(PIO_WATCH, SM_BUS_WRITE, pio_add_program(PIO_WATCH, &bus_wr_ports_program));
    } else {
        bus_wr_program_init(PIO_WATCH, SM_BUS_WRITE, pio_add_program(PIO_WATCH, &bus_wr_program));
        wake = static_cast<pio_interrupt_source>(pis_sm0_rx_fifo_not_empty + SM_BUS_WRITE);
    }

    const uint irq = pio_get_irq_num(PIO_WATCH, 0);
    pio_set_irq0_source_enabled(PIO_WATCH, wake, true);
    irq_set_exclusive_handler(irq, bus_wr_isr);
    // Выше чтения портов: запись должна успеть до чтения того же байта, около
    // 1.7 мкс - ПЗУ DivMMC проверяет ОЗУ (inc (hl) / cp (hl) по 0x3D00).
    irq_set_priority(irq, IRQ_PRIO_BUS_WR);
    irq_set_enabled(irq, true);

    pio_sm_set_enabled(PIO_WATCH, SM_BUS_WRITE, true);
}

void setup_trap() {
    // rom_trap в pio0 рядом с детектором чтения (8 команд с отсевом A14/A15):
    // адрес выборки ниже 0x4000 - в очередь, её забирает канал, не ядро.
    const uint off = pio_add_program(PIO_DETECT, &rom_trap_program);
    pio_sm_claim(PIO_DETECT, SM_ROM_TRAP);
    rom_trap_program_init(PIO_DETECT, SM_ROM_TRAP, off, PIN_A0);

    // Оба склейщика в блоке звука: пины шины им нужны только A8..A13 (база
    // GPIO 16 стоит с загрузки платы). Места там хватает именно в режиме
    // DivMMC: решатель DOS заводится только без него - дисковая система одна.
    const uint off_join = pio_add_program(PIO_AUDIO, &trap_join_program);
    s_sm_trap_join      = static_cast<int>(pio_claim_unused_sm(PIO_AUDIO, true));
    const auto join_sm  = static_cast<uint>(s_sm_trap_join);
    trap_join_program_init(PIO_AUDIO, join_sm, off_join, PIN_A8, PIN_A8 + 5u, reinterpret_cast<uintptr_t>(s_trap_lo),
                           reinterpret_cast<uintptr_t>(trap_page_map()));

    // Разборщик маршрута и второй уровень: читает запись первого уровня и
    // либо дописывает её старшими битами адреса, либо отдаёт как есть.
    const uint off_route = pio_add_program(PIO_AUDIO, &trap_route_program);
    s_sm_trap_route      = static_cast<int>(pio_claim_unused_sm(PIO_AUDIO, true));
    const auto route_sm  = static_cast<uint>(s_sm_trap_route);
    trap_route_program_init(PIO_AUDIO, route_sm, off_route, PIN_A8);

    s_dma_trap_in      = dma_claim_unused_channel(true);
    s_dma_trap_addr    = dma_claim_unused_channel(true);
    s_dma_trap_entry   = dma_claim_unused_channel(true);
    s_dma_trap_addr2   = dma_claim_unused_channel(true);
    s_dma_trap_entry2  = dma_claim_unused_channel(true);
    s_dma_trap_word    = dma_claim_unused_channel(true);
    s_dma_trap_note    = dma_claim_unused_channel(true);
    const auto ch_in   = static_cast<uint>(s_dma_trap_in);
    const auto ch_word = static_cast<uint>(s_dma_trap_word);

    // Слово варианта - в очередь детектора; до первого трапа стоит на слове
    // "выйти" (подстановки по трапу нет).
    setup_data_channel(ch_word, &PIO_DETECT->txf[SM_ROM_DETECT], DMA_SIZE_32);
    // Отметка сработавшего трапа: по окончании слова его адрес (read_addr
    // канала слова, без приращения) - в s_trap_last. Пустой триггер канал
    // слова не запускает, отметку тоже.
    const auto ch_note = static_cast<uint>(s_dma_trap_note);
    setup_data_channel(ch_note, &s_trap_last, DMA_SIZE_32);
    dma_channel_set_read_addr(ch_note, &dma_hw->ch[ch_word].read_addr, false);
    {
        dma_channel_config_t wc = dma_get_channel_config(ch_word);
        channel_config_set_chain_to(&wc, ch_note);
        dma_channel_set_config(ch_word, &wc, false);
    }
    // Второй уровень: разборщик -> указатель на слово -> триггер канала
    // слова (ноль - стоп). Ставится раньше первого: первый кладёт в очередь
    // разборщика, и к тому времени тот должен быть обслужен.
    setup_chain(static_cast<uint>(s_dma_trap_addr2), static_cast<uint>(s_dma_trap_entry2), &PIO_AUDIO->rxf[route_sm], &dma_hw->ch[ch_word].al3_read_addr_trig,
                pio_get_dreq(PIO_AUDIO, route_sm, false), DMA_SIZE_32);
    // Первый уровень: склейщик -> запись карты -> очередь разборщика.
    setup_chain(static_cast<uint>(s_dma_trap_addr), static_cast<uint>(s_dma_trap_entry), &PIO_AUDIO->rxf[join_sm], &PIO_AUDIO->txf[route_sm],
                pio_get_dreq(PIO_AUDIO, join_sm, false), DMA_SIZE_32);
    // Адрес выборки: rom_trap -> склейщик. Устроен как адресный канал
    // цепочки (высокий приоритет, сам перевзводится), запускается сразу.
    setup_addr_channel(ch_in, &PIO_AUDIO->txf[join_sm], &PIO_DETECT->rxf[SM_ROM_TRAP], pio_get_dreq(PIO_DETECT, SM_ROM_TRAP, false));
    dma_channel_start(ch_in);

    pio_sm_set_enabled(PIO_AUDIO, join_sm, true);
    pio_sm_set_enabled(PIO_AUDIO, route_sm, true);
    pio_sm_set_enabled(PIO_DETECT, SM_ROM_TRAP, true);
}

// hold - склейщик с удержанием чтения (/WAIT), только TR-DOS: в прочих
// режимах /WAIT ставится программно (wait_late).
void setup_ports(BringUp mode, bool hold = false) {
    pio_sm_claim(PIO_WATCH, SM_PORT_DETECT);
    if (rom_emu_enabled()) {
        port_detect_program_init(PIO_WATCH, SM_PORT_DETECT, pio_add_program(PIO_WATCH, &port_detect_program), PIN_RD_N, PIN_A0,
                                 reinterpret_cast<uintptr_t>(s_porttab));
    } else {
        // Флаг DOS - IRQ блока pio0.
        dos_ports_enable();
        port_detect_dos_program_init(PIO_WATCH, SM_PORT_DETECT, pio_add_program(PIO_WATCH, &port_detect_dos_program), PIN_RD_N, PIN_A0,
                                     reinterpret_cast<uintptr_t>(bus_porttab_dos), PIO_SM0_EXECCTRL_STATUS_N_VALUE_IRQ_PREVPIO | IRQ_DOS);
    }

    // Склейщик - в блоке звука: из шины ему нужны только A8..A15, а они в
    // окне базы GPIO 16, которую ставит i2s_sink_set_block_base до этого
    // места. Запускает склейщик очередь, а не шина, линии управления ему не
    // нужны - в блоках с базой 0 места под программу не осталось.
    s_sm_port_join     = static_cast<int>(pio_claim_unused_sm(PIO_AUDIO, true));
    const uint join_sm = static_cast<uint>(s_sm_port_join);
    if (hold) {
        port_join_hold_program_init(PIO_AUDIO, join_sm, pio_add_program(PIO_AUDIO, &port_join_hold_program), PIN_A8, PIN_WAIT_N);
        // /WAIT: уровень 0 и вход, пока вывод не отдан блоку -
        // удержание тянет линию только направлением.
        pio_sm_set_pins_with_mask64(PIO_AUDIO, join_sm, 0, 1ull << PIN_WAIT_N);
        pio_sm_set_pindirs_with_mask64(PIO_AUDIO, join_sm, 0, 1ull << PIN_WAIT_N);
        s_hold_up = true;
    } else {
        port_join_program_init(PIO_AUDIO, join_sm, pio_add_program(PIO_AUDIO, &port_join_program), PIN_A8);
    }

    s_dma_port_addr = dma_claim_unused_channel(true);
    s_dma_port_ptr  = dma_claim_unused_channel(true);
    s_dma_port_join = dma_claim_unused_channel(true);

    // Канал выдачи байта - общий с чтением памяти: циклы MREQ и IORQ у Z80
    // взаимно исключены, и обе цепочки уже льют в одну очередь rom_serve.
    // С эмуляцией ПЗУ канал завёл setup_memory_read; без неё чтения памяти
    // нет, канал берётся свой.
    if (mode == BringUp::PortsOnly) {
        s_dma_byte_data = dma_claim_unused_channel(true);
        setup_data_channel(s_dma_byte_data, &PIO_SERVE->txf[SM_SERVE], DMA_SIZE_8);
    }

    // Уровень 1: детектор дал &porttab[порт]; оттуда читается запись и
    // уходит склейщику. Нулевую он отбрасывает сам - так решается "порт не
    // наш".
    setup_chain(s_dma_port_addr, s_dma_port_ptr, &PIO_WATCH->rxf[SM_PORT_DETECT], &PIO_AUDIO->txf[join_sm], pio_get_dreq(PIO_WATCH, SM_PORT_DETECT, false),
                DMA_SIZE_32);

    // Уровень 2: склейщик дал адрес ячейки, запись в триггерный регистр
    // запускает выдачу байта.
    setup_addr_channel(s_dma_port_join, &dma_hw->ch[s_dma_byte_data].al3_read_addr_trig, &PIO_AUDIO->rxf[join_sm], pio_get_dreq(PIO_AUDIO, join_sm, false));
    dma_channel_start(s_dma_port_join);
    pio_sm_set_enabled(PIO_AUDIO, join_sm, true);

    // Сигнал о состоявшемся чтении - по завершению переноса у канала
    // адреса. Фильтр "только наши порты" даёт железо: склейщик отдаёт адрес,
    // только когда запись не нулевая. Канал выдачи байта для этого не
    // годится: с DivMMC он отвечает и на чтения памяти.
    //
    // Своя линия DMA_IRQ: линию звука занимает драйвер I2S
    // (irq_set_exclusive_handler, приоритет планировщика).
    dma_irqn_set_channel_enabled(DMA_IRQ_INDEX_PORT_RD, s_dma_port_join, true);
    irq_set_exclusive_handler(DMA_IRQ_NUM(DMA_IRQ_INDEX_PORT_RD), port_rd_isr);
    // Ниже записи: следующее чтение порта карты Z80 сделает не раньше чем
    // через несколько команд.
    irq_set_priority(DMA_IRQ_NUM(DMA_IRQ_INDEX_PORT_RD), IRQ_PRIO_PORT_RD);
    irq_set_enabled(DMA_IRQ_NUM(DMA_IRQ_INDEX_PORT_RD), true);

    pio_sm_set_enabled(PIO_WATCH, SM_PORT_DETECT, true);
}

} // namespace

namespace {

// NMI - вход: линию ведёт машина, выход в единицу при нажатой кнопке -
// короткое замыкание. Защёлка выхода в нуле: запрос NMI - переключение в
// выход; /NMI срабатывает по фронту, держать линию не нужно.
//
// Буфер ввода включён: Errata E9 не грозит, линия подтянута машиной.
void nmi_line_to_input() {
    gpio_put(PIN_NMI_N, 0);
    gpio_set_dir(PIN_NMI_N, GPIO_IN);
    gpio_disable_pulls(PIN_NMI_N);
    gpio_set_input_enabled(PIN_NMI_N, true);
}

// Окно включения TR-DOS: выборка команды по адресу 0x3Dxx. Значимый только
// старший байт, младший автомат не разбирает.
constexpr uint8_t kTrDosWindowHi = 0x3d;

// Слежение за сбросом машины в pio0: там видны M1 (окно выводов 0..31), а
// без дисковой системы блок свободен. Нет места - строка в журнал, слежения
// нет.
void setup_reset_watch() {
    if (!pio_can_add_program(PIO_DETECT, &reset_watch_program)) {
        debug_log("bus: no room in pio0 for the machine reset watch\n");
        return;
    }
    const uint off   = pio_add_program(PIO_DETECT, &reset_watch_program);
    s_sm_reset_watch = static_cast<int>(pio_claim_unused_sm(PIO_DETECT, true));
    const auto sm    = static_cast<uint>(s_sm_reset_watch);
    // 50 тактов Z80 на 3.5 МГц, проход - два такта автомата.
    constexpr uint64_t kZ80Hz     = 3500000u;
    constexpr uint64_t kZ80Cycles = 50u;
    const auto passes             = static_cast<uint32_t>(static_cast<uint64_t>(clock_get_hz(clk_sys)) * kZ80Cycles / kZ80Hz / 2u);
    reset_watch_program_init(PIO_DETECT, sm, off, PIN_M1_N, passes);
    pio_sm_set_enabled(PIO_DETECT, sm, true);
    debug_logf("bus: machine reset watch on, pio0 sm %u, %" PRIu32 " passes\n", sm, passes);
}

// Ответчик шины rom_serve с передачей OE_N: один на порты и память.
// Запускать последним, после всех, кто кладёт ему байты.
void setup_serve() {
    const uint off_serve = pio_add_program(PIO_SERVE, &rom_serve_program);
    pio_sm_claim(PIO_SERVE, SM_SERVE);
    rom_serve_program_init(PIO_SERVE, SM_SERVE, off_serve, PIN_BUFF_OE_N, PIN_RD_N, PIN_D0);

    // Покой - единица, шина к МК: ноль автомат выставляет сам на время
    // выдачи байта. Отданный нулём, буфер стоит открытым наружу до первой
    // выдачи, и без DivMMC ждать её не от кого - машина не может прочитать
    // своё ПЗУ и не доходит до наших портов.
    oe_handoff(PIO_SERVE, SM_SERVE, pio_encode_sideset_opt(1, 1));
}

// Чтение памяти: детектор и rom_join, четыре канала двух цепочек, запуск
// по порядку. База детектора - из s_page_variant: звать после divmmc_reset.
void setup_memory_read() {
    // Путь по цепочкам DMA.
    const uint off_detect = pio_add_program(PIO_DETECT, &rom_detect_program);
    const uint off_join   = pio_add_program(PIO_DETECT, &rom_join_program);

    pio_sm_claim(PIO_DETECT, SM_ROM_DETECT);
    pio_sm_claim(PIO_DETECT, SM_ROM_JOIN);

    // База - выбранного варианта: его выставил divmmc_reset.
    // ROM_BLK_N с этого места ведёт детектор: младший разряд базы варианта.
    rom_detect_program_init(PIO_DETECT, SM_ROM_DETECT, off_detect, PIN_RD_N, PIN_A8, PIN_ROM_BLK_N,
                            reinterpret_cast<uintptr_t>(&s_pagetabs[s_page_variant][0][0]));
    // ROM_BLK_N ведут оба: детектор по варианту, склейщик по странице (3Dxx).
    rom_join_program_init(PIO_DETECT, SM_ROM_JOIN, off_join, PIN_A0, PIN_ROM_BLK_N);

    dma_over_cores();

    s_dma_tab_addr  = dma_claim_unused_channel(true);
    s_dma_tab_data  = dma_claim_unused_channel(true);
    s_dma_byte_addr = dma_claim_unused_channel(true);
    s_dma_byte_data = dma_claim_unused_channel(true);

    // Уровень 1: детектор просит запись таблицы, ответ уходит rom_join.
    setup_chain(s_dma_tab_addr, s_dma_tab_data, &PIO_DETECT->rxf[SM_ROM_DETECT], &PIO_DETECT->txf[SM_ROM_JOIN], pio_get_dreq(PIO_DETECT, SM_ROM_DETECT, false),
                DMA_SIZE_32);
    // Уровень 2: rom_join просит байт, ответ уходит rom_serve. Байт, а не
    // слово: страницы сырые, готовые слова стоили бы 32 КБ за каждые 8.
    setup_chain(s_dma_byte_addr, s_dma_byte_data, &PIO_DETECT->rxf[SM_ROM_JOIN], &PIO_SERVE->txf[SM_SERVE], pio_get_dreq(PIO_DETECT, SM_ROM_JOIN, false),
                DMA_SIZE_8);

    // Порядок запуска, а не одновременность: автоматы в разных блоках, а
    // pio_enable_sm_mask_in_sync работает в одном блоке. Детектор с rom_join -
    // синхронно в pio0, rom_serve - после них: до этого места идёт передача
    // OE_N в PIO без глитча; запущенный раньше, он работает с ненастроенной
    // линией буфера и выводит мусор на шину.
    pio_enable_sm_mask_in_sync(PIO_DETECT, (1u << SM_ROM_DETECT) | (1u << SM_ROM_JOIN));

    pio_sm_set_enabled(PIO_SERVE, SM_SERVE, true);
}

} // namespace

// Выравнивания обязательны: склейщики собирают адрес склейкой "база или
// индекс со сдвигом на 2", а не сложением.
//
// Первый уровень - 1024: восемь бит индекса (A0..A7) плюс два бита
// масштаба. Подтаблицы - 128: пять бит (A8..A12) плюс два; они лежат в
// дырах таблицы страниц, выровненных на 512, по четыре строки на дыру.
alignas(kTrapLoEntries * sizeof(uint32_t)) SOUNDSINTH_BUSMEM("traplo") uint32_t s_trap_lo_storage[kTrapLoEntries];

void rom_emu_init() {
    // Выравнивание карт держит alignas, но склейщики молча перепутали бы
    // адреса, сойди оно: проверяется здесь, а не на шине.
    if ((reinterpret_cast<uintptr_t>(s_trap_lo) & (kTrapLoEntries * sizeof(uint32_t) - 1u)) != 0u) {
        panic("rom_emu: trap level 1 at 0x%08x is not aligned to 1 KB", static_cast<unsigned>(reinterpret_cast<uintptr_t>(s_trap_lo)));
    }
    if ((reinterpret_cast<uintptr_t>(trap_sub(0)) & (kTrapSubEntries * sizeof(uint32_t) - 1u)) != 0u) {
        panic("rom_emu: trap sub-tables at 0x%08x are not aligned to 128 B", static_cast<unsigned>(reinterpret_cast<uintptr_t>(trap_sub(0))));
    }
    nmi_line_to_input();

    // Все записи - "не наша": и в вариантах, которые не заполняются. Дыры
    // не трогаются - в них карты трапов.
    for (uint32_t vi = 0; vi < PAGE_TAB_VARIANTS; ++vi) {
        if (pagetab_is_hole(vi)) continue;
        for (auto& half : s_pagetabs[vi]) {
            for (uint32_t& e : half) {
                e = kPageNotOurs;
            }
        }
    }
    // Страницы 0x0000-0x3FFF ставит divmmc вслед за портом 0xE3; память выше
    // 0x4000 - машины.
    divmmc_reset();

    setup_gpio(BringUp::RomEmulation);
    setup_serve();
    setup_memory_read(); // после divmmc_reset: база детектора - выбранный им вариант
    setup_bus_wr(BringUp::RomEmulation);
    setup_trap();
    setup_ports(BringUp::RomEmulation);

    // 0x0000-0x1FFF - ПЗУ DivMMC, 0x2000-0x3FFF - его страница ОЗУ; блокировкой
    // ПЗУ машины распоряжается divmmc вслед за подстановкой (начальное
    // состояние - выключено, его выставил divmmc_reset()).
    debug_log("rom_emu: DivMMC -- ROM at 0x0000-0x1FFF, RAM at 0x2000-0x3FFF,"
              " machine ROM blocked while mapped\n");
}

namespace {

// Своё ПЗУ Пентагона; образ уже разложен в блоке.
//
// Цепочка одна: автомат отдаёт готовый адрес байта, канал пишет его в
// триггер канала выдачи, тот кладёт байт rom_serve. Таблицы страниц нет:
// страница - целые 16 КБ.
//
// Флаг DOS ставится до запуска: Пентагон стартует со страницы 0.
void setup_pentagon_read() {
    s_pentagon_word = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pentagon_rom_block()) >> kPentagonWordShift);

    const uint off_rom   = pio_add_program(PIO_DETECT, &pentagon_rom_program);
    const uint off_enter = pio_add_program(PIO_DETECT, &dos_enter_program);
    pio_sm_claim(PIO_DETECT, SM_PENTAGON_ROM);
    pio_sm_claim(PIO_DETECT, SM_DOS_ENTER);
    pentagon_rom_program_init(PIO_DETECT, SM_PENTAGON_ROM, off_rom, PIN_A0, PIN_RD_N, s_pentagon_word);
    pentagon_state_after_reset();
    dos_enter_program_init(PIO_DETECT, SM_DOS_ENTER, off_enter, PIN_A0, PIN_M1_N, kTrDosWindowHi);

    dma_over_cores();
    s_dma_byte_addr = dma_claim_unused_channel(true);
    s_dma_byte_data = dma_claim_unused_channel(true);
    setup_chain(s_dma_byte_addr, s_dma_byte_data, &PIO_DETECT->rxf[SM_PENTAGON_ROM], &PIO_SERVE->txf[SM_SERVE],
                pio_get_dreq(PIO_DETECT, SM_PENTAGON_ROM, false), DMA_SIZE_8);
}

// Фильтр 7FFD в pio2 и кольцо снимков записи в порт. Канал кольца берёт
// снимок из очереди bus_wr и по каждому слову запускает канал копии, тот
// отдаёт это же слово фильтру. Кольца у обоих одного размера и шага, и
// идут они в ногу. Звать после setup_bus_wr.
void setup_paging_filter() {
    const uint off = pio_add_program(PIO_AUDIO, &paging_filter_program);
    const uint sm  = pio_claim_unused_sm(PIO_AUDIO, true);
    paging_filter_program_init(PIO_AUDIO, sm, off, s_pentagon_word >> 1);
    // Слово базы фильтра - в очередь автомата отдачи.
    setup_fifo_channel(dma_claim_unused_channel(true), &PIO_DETECT->txf[SM_PENTAGON_ROM], &PIO_AUDIO->rxf[sm], pio_get_dreq(PIO_AUDIO, sm, false));

    constexpr uint kRingBits = 7;
    static_assert((1u << kRingBits) == kWrRingBytes, "the DMA ring is the size of the write ring");
    s_dma_wr_ring     = static_cast<int>(dma_claim_unused_channel(true));
    const uint ch_cp  = dma_claim_unused_channel(true);
    const auto ch_rng = static_cast<uint>(s_dma_wr_ring);

    dma_channel_config_t cp = dma_channel_get_default_config(ch_cp);
    channel_config_set_dreq(&cp, pio_get_dreq(PIO_AUDIO, sm, true));
    channel_config_set_read_increment(&cp, true);
    channel_config_set_write_increment(&cp, false);
    channel_config_set_ring(&cp, false, kRingBits);
    channel_config_set_transfer_data_size(&cp, DMA_SIZE_32);
    channel_config_set_chain_to(&cp, ch_cp);
    dma_channel_configure(ch_cp, &cp, &PIO_AUDIO->txf[sm], s_wr_ring, 1, false);

    dma_channel_config_t rc = dma_channel_get_default_config(ch_rng);
    channel_config_set_dreq(&rc, pio_get_dreq(PIO_WATCH, SM_BUS_WRITE, false));
    channel_config_set_read_increment(&rc, false);
    channel_config_set_write_increment(&rc, true);
    channel_config_set_ring(&rc, true, kRingBits);
    channel_config_set_transfer_data_size(&rc, DMA_SIZE_32);
    channel_config_set_chain_to(&rc, ch_cp);
    dma_channel_configure(ch_rng, &rc, s_wr_ring, &PIO_WATCH->rxf[SM_BUS_WRITE], dma_encode_transfer_count_with_self_trigger(1), true);

    pio_sm_set_enabled(PIO_AUDIO, sm, true);
}

// Вывод DOS_N - автомат в pio2 по флагу DOS блока pio0.
void setup_dos_drive() {
    pio_set_gpio_base(PIO_AUDIO, 16);
    const uint off      = pio_add_program(PIO_AUDIO, &dos_drive_program);
    const uint drive_sm = pio_claim_unused_sm(PIO_AUDIO, true);
    dos_drive_program_init(PIO_AUDIO, drive_sm, off, PIN_DOS_N);
    pio_sm_set_enabled(PIO_AUDIO, drive_sm, true);
}

// Сброс машины без reset_watch: спады M1 считает PWM (вход B у GPIO3).
// Выход пина PWM запрещён перекрытием: линию M1 ведёт процессор. Вход пина
// видят все блоки сразу, автоматы PIO читают его как прежде.
void setup_m1_counter() {
    const uint slice = pwm_gpio_to_slice_num(PIN_M1_N);
    pwm_config c     = pwm_get_default_config();
    pwm_config_set_clkdiv_mode(&c, PWM_DIV_B_FALLING);
    pwm_config_set_clkdiv(&c, 1.0f);
    gpio_set_oeover(PIN_M1_N, GPIO_OVERRIDE_LOW);
    gpio_set_function(PIN_M1_N, GPIO_FUNC_PWM);
    pwm_init(slice, &c, true);
}

// Шина своего ПЗУ: порты как без эмуляции (захват записи без ветки памяти),
// канал выдачи байта - общий с памятью. ROM_BLK_N - выход SIO в нуле до
// выключения платы: с запуска автоматов или с первого сброса машины.
void bring_up_pentagon() {
    setup_gpio(BringUp::RomEmulation);
    setup_serve();
    setup_pentagon_read();
    setup_bus_wr(BringUp::PortsOnly);
    setup_ports(BringUp::RomEmulation);
    setup_paging_filter();
    if (s_pentagon_drive_dos) setup_dos_drive();
    setup_m1_counter();
    pio_enable_sm_mask_in_sync(PIO_DETECT, (1u << SM_PENTAGON_ROM) | (1u << SM_DOS_ENTER));
    pio_sm_set_enabled(PIO_SERVE, SM_SERVE, true);
    // Машина в сбросе платы - ПЗУ сразу. Работает (RESET_SIGNAL=0) - по её
    // первому сбросу: подменить ПЗУ под исполняемым кодом - мусор на экране.
    if (gpio_get_out_level(PIN_RESET_N)) {
        gpio_put(PIN_ROM_BLK_N, 0);
    } else {
        s_rom_take_on_reset = true;
        debug_log("bus: Pentagon ROM waits for the machine reset - the machine runs (RESET_SIGNAL=0)\n");
    }
    debug_logf("bus: Pentagon ROM from 0x%08" PRIx32 ", DOS_N %s\n", s_pentagon_word << kPentagonWordShift, s_pentagon_drive_dos ? "driven" : "not driven");
}

// Триггер TR-DOS: отметка выборки в pio0, решение и вывод DOS_N в pio2.
// Блоки разные: M1, RD и адрес видит только блок с окном выводов 0..31, а
// до DOS_N достаёт только блок с окном 16..47. Флаг отметки автомат pio2
// берёт у соседнего блока сам. Сброс машины считает PWM: reset_watch в
// pio0 не помещается.
void setup_trdos() {
    trdos_state_after_reset();
    const uint off_fetch = pio_add_program(PIO_DETECT, &trdos_fetch_program);
    pio_sm_claim(PIO_DETECT, SM_TRDOS_FETCH);
    trdos_fetch_program_init(PIO_DETECT, SM_TRDOS_FETCH, off_fetch, PIN_A0, PIN_M1_N, nav_page() != nullptr ? kNavEntry : kNavNoEntry);

    // Окно выводов блока - общее со звуком, и значение у них одно.
    pio_set_gpio_base(PIO_AUDIO, 16);
    const uint gate_sm = pio_claim_unused_sm(PIO_AUDIO, true);
    // Рядом Beta Disk машины: DOS_N ведёт его триггер, флаг DOS - по линии.
    if (s_trdos_ext) {
        gpio_pull_up(PIN_DOS_N);
        gpio_set_dir(PIN_DOS_N, GPIO_IN);
        dos_follow_program_init(PIO_AUDIO, gate_sm, pio_add_program(PIO_AUDIO, &dos_follow_program), PIN_DOS_N);
        debug_log("bus: TR-DOS follows the DOS_N line of the machine Beta Disk\n");
    } else {
        trdos_gate_program_init(PIO_AUDIO, gate_sm, pio_add_program(PIO_AUDIO, &trdos_gate_program), PIN_A8, kTrDosWindowHi);
        setup_dos_drive();
    }
    setup_m1_counter();
    s_trdos_up = true;
    pio_sm_set_enabled(PIO_AUDIO, gate_sm, true);
}

// Отдача ПЗУ навигатора: цепочка одна - автомат отдаёт готовый адрес байта.
// Без навигатора автомат заведён тот же, флага ему не ставит никто.
void setup_trdos_read() {
    const uint off = pio_add_program(PIO_DETECT, &trdos_nav_program);
    pio_sm_claim(PIO_DETECT, SM_TRDOS_NAV);
    trdos_nav_program_init(PIO_DETECT, SM_TRDOS_NAV, off, PIN_A0, PIN_RD_N, PIN_ROM_BLK_N, nav_prepare());
    dma_over_cores();
    s_dma_byte_addr = dma_claim_unused_channel(true);
    s_dma_byte_data = dma_claim_unused_channel(true);
    setup_chain(s_dma_byte_addr, s_dma_byte_data, &PIO_DETECT->rxf[SM_TRDOS_NAV], &PIO_SERVE->txf[SM_SERVE], pio_get_dreq(PIO_DETECT, SM_TRDOS_NAV, false),
                DMA_SIZE_8);
}

// TR-DOS с ПЗУ машины: порты с таблицей при DOS, захват записи с веткой
// памяти (окно ОЗУ навигатора), отдача ПЗУ навигатора, триггер. Канал
// выдачи байта - общий с памятью. Подтяжки - и памяти, и портов.
void bring_up_trdos() {
    setup_gpio(BringUp::RomEmulation);
    gpio_pull_up(PIN_IORQ_N);
    gpio_pull_up(PIN_WR_N);
    setup_serve();
    setup_trdos_read();
    setup_bus_wr(BringUp::RomEmulation);
    setup_ports(BringUp::RomEmulation, true);
    setup_trdos();
    pio_enable_sm_mask_in_sync(PIO_DETECT, (1u << SM_TRDOS_NAV) | (1u << SM_TRDOS_FETCH));
    pio_sm_set_enabled(PIO_SERVE, SM_SERVE, true);
    debug_logf("bus: TR-DOS, image navigator %s\n", nav_page() != nullptr ? "on" : "off");
}

// Без эмуляции ПЗУ шину поднимает только путь портов - тот же, что с ней:
// детектор, указатели с пустым триггером, общий ответчик, захват записи
// без ветки памяти. Ответчик включается последним.
void bring_up_ports_only() {
    setup_gpio(BringUp::PortsOnly);
    setup_serve();
    dma_over_cores();
    setup_bus_wr(BringUp::PortsOnly);
    setup_ports(BringUp::PortsOnly);
    pio_sm_set_enabled(PIO_SERVE, SM_SERVE, true);
    if (reset_watch_enabled()) setup_reset_watch();
}
} // namespace

void plugin_ports_init(machine::protocol::HostProtocol& protocol) {
    s_protocol = &protocol;

    s_wr_table[PORT_DAT] = port_write_dat;
    // Порт команд хост и читает, и пишет (команды) - регистрируются оба
    // направления.
    s_wr_table[PORT_CMD] = port_write_cmd;
    // Выставление кадра отдаётся протоколу: он решает, что выставить, платформа -
    // как (кодирует слова и публикует статус последним).
    protocol.set_arm(&arm_frame, nullptr, &hide_frame);
    port_set_read(PORT_CMD, machine::protocol::HostProtocol::kStNone);

    // С эмуляцией ПЗУ путь портов поднял rom_emu_init.
    if (rom_emu_enabled()) return;
    if (pentagon_rom_enabled()) {
        bring_up_pentagon();
    } else if (trdos_enabled()) {
        bring_up_trdos();
    } else {
        bring_up_ports_only();
    }
}

} // namespace rp2350::hostlink
