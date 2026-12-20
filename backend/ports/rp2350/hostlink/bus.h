// SPDX-License-Identifier: MIT
#pragma once

// Логика шины Z80.
//
// Автоматы PIO разделены по сигналу: циклы IORQ отдельно от циклов MREQ и
// трапов.

#include <cstdint>

#include "hardware/gpio.h"
#include "hardware/structs/sio.h"

#include "hw_config.h"

namespace machine::protocol {
class HostProtocol;
} // namespace machine::protocol

namespace rp2350::hostlink {

// --- Пины и режим ---

inline constexpr uint kPinBuffOeN = 2; // 0 - данные МК на шину, 1 - с шины на МК
inline constexpr uint kPinM1N     = 3; // используется эмуляцией ПЗУ
inline constexpr uint kPinWrN     = 4;
inline constexpr uint kPinRdN     = 5;
inline constexpr uint kPinIorqN   = 6;
inline constexpr uint kPinMreqN   = 7;  // используется эмуляцией ПЗУ
inline constexpr uint kPinA0      = 8;  // A0..A7 = GPIO 8..15
inline constexpr uint kPinD0      = 24; // D0..D7 = GPIO 24..31
inline constexpr uint kAddrLines  = 16; // A0..A15
inline constexpr uint kDataLines  = 8;  // D0..D7

// Резерв: с загрузки - входы без буфера, до stdio_uart_init_full - он
// отдаёт их UART0 журнала (GPIO32 - вывод, GPIO33 - приём команд
// авторежима, rp2350/remote.h) и сам включает входной буфер. Не входят
// GPIO0 (PSRAM CS, XIP_CS1: gpio_init отнимет его у контроллера памяти,
// HardFault), GPIO35 (NMI) и GPIO40-43 (карта: MISO читается, входной
// буфер нужен).
inline constexpr uint kReservedPins[] = {32, 33};
// Блокировка ПЗУ машины: низкий уровень гасит её ПЗУ и отдаёт окно нам.
//
// Проверено на железе: при нуле машина не грузится и процессор
// читает с шины 0xFF (ПЗУ погашено), при единице грузится как обычно.
//
// Сигнал доходит до платы через перемычку, поэтому пин нельзя держать
// плавающим входом: линия может защёлкнуться на произвольном уровне и
// глушить ПЗУ машины. С загрузки - выход в единице (блокировки нет).
//
// В режиме DivMMC пином владеет детектор чтения памяти (rom_detect): уровень
// - по чётности варианта таблицы, и склейщик rom_join - по странице (окно
// 3Dxx без подстановки).
inline constexpr uint kPinRomBlkN = 1;

// До передачи пина автомату: уровень через SIO.
inline void release_host_rom() {
    gpio_put(kPinRomBlkN, 1);
}

inline constexpr uint kPinNmiN   = 35;
inline constexpr uint kPinResetN = 47;

// Признак ПЗУ TR-DOS для машины с интерфейсом Beta: ноль - страничено ПЗУ
// TR-DOS. С загрузки - вход с подтяжкой; выходом его делает только dos_drive
// в pio2 (TR-DOS без EXT BDI, своё ПЗУ с DOS_N).
inline constexpr uint kPinDosN = 34;

// Перемычка режима загрузки: замкнута на землю - плата поднимает
// конфигуратор. Вывод уже несёт перемычку на плате и прошивкой больше
// нигде не читается; подтяжка вверх своя, внешней на нём нет.
inline constexpr uint kPinBootJumper = 37;

// /WAIT шины Z80 - открытый сток: в выходном регистре всегда ноль, линию
// тянет вниз включение выхода, отпускает выключение. Единицу плата не
// выдаёт никогда: к ней линию тянет машина. Вывод берут Wi-Fi (через SIO;
// CTS модуля на нём не используется) и TR-DOS (автомат port_join_hold).
inline constexpr uint kPinWaitN = 36;

inline void wait_line_init() {
    gpio_init(kPinWaitN);
    gpio_disable_pulls(kPinWaitN);
    gpio_put(kPinWaitN, 0);
    gpio_set_dir(kPinWaitN, GPIO_IN);
}

inline void assert_wait() {
    sio_hw->gpio_hi_oe_set = 1u << (kPinWaitN - 32u);
}

inline void release_wait() {
    sio_hw->gpio_hi_oe_clr = 1u << (kPinWaitN - 32u);
}

// Единица в выходной регистр DOS_N; пока вывод - вход, линия не меняется.
inline void release_host_trdos() {
    gpio_put(kPinDosN, 1);
}

// Режим шины на эту загрузку: что из устройств машины ведёт плата. Дисковая
// система одна: эмуляция ПЗУ, своё ПЗУ и TR-DOS друг друга исключают.
struct BusMode {
    bool rom_emu;   // эмуляция ПЗУ: DivMMC с прошитым ПЗУ или конфигуратор
    bool pentagon;  // своё ПЗУ Пентагона из слота флеша
    bool drive_dos; // своему ПЗУ - вести DOS_N на машину (DISKSYS=TRDOS)
    bool trdos;     // плата ведёт триггер TR-DOS с ПЗУ машины
    // EXT BDI: рядом Beta Disk машины, DOS_N плата не ведёт, вывод - вход с
    // подтяжкой; флаг DOS повторяет линию, без провода DOS не включается.
    bool ext;
    bool bdi; // Beta Disk платы: навигатор образов по NMI
};
// Ставится один раз при загрузке, из настроек, до подъёма шины и до всех,
// кто спрашивает режим: менять раскладку PIO и таблицу страниц у работающей
// машины незачем и опасно.
void bus_mode_set(const BusMode& m);
// true - эмуляция ПЗУ поднята: подставляет память и держит ПЗУ машины.
bool rom_emu_enabled();
bool trdos_enabled();
// Страница обмена навигатора - начало банка N0, у Z80 0x2000; nullptr -
// навигатора на шине нет.
uint8_t* nav_page();
// Банк N1 навигатора: сохранённый экран, данные запуска программы.
uint8_t* nav_data();
// Меню навигатора открыто: флаг NMI до второго байта его RETN.
bool nav_open();
// Последняя запись машины в 7FFD целиком, после сброса ноль.
uint8_t port_7ffd();

// Сколько сбросов машины замечено с загрузки.
uint32_t machine_resets_seen();

// Состояние после сброса машины: TR-DOS - флаги DOS, ПЗУ 48, закрытия 7FFD
// и навигатора сняты; своё ПЗУ - DOS включён, страница 0. Без них - только
// выходной регистр DOS_N.
void dos_state_after_reset();

// Режим конфигуратора настроек. Ставится раньше режима шины: по нему
// настройки берут геймпад и мышь. С ним BusMode::rom_emu: механизм
// подстановки тот же, меняются образ ПЗУ и начальное состояние - CONMEM
// держится с первой выборки, чтобы машина стартовала прямо в наше ПЗУ.
void config_rom_set_enabled(bool on);
bool config_rom_enabled();

// Страница настроек глазами машины: 0x2000-0x3FFF, банк 0 ОЗУ DivMMC.
// Плата пишет её прямо - это её массив в SRAM.
uint8_t* config_rom_page();
uint32_t config_rom_page_bytes();

// Своё ПЗУ Пентагона: 64 КБ, страницы 0 - сервис, 1 - TR-DOS, 2 - 128,
// 3 - 48; страница = (DOS ? 0 : 2) + бит 4 порта 7FFD. Отдаётся из ОЗУ
// DivMMC, поэтому только без DivMMC. BusMode::drive_dos - вести DOS_N на
// машину (DISKSYS=TRDOS: порты дисковода машины отвечают только при нём).
inline constexpr uint32_t kPentagonRomBytes = 65536;
// Разложить образ в памяти отдачи. false - образ стёрт (одни 0xFF).
bool pentagon_rom_load(const uint8_t* image);
bool pentagon_rom_enabled();
// Блок 64 КБ на границе 64 КБ внутри ОЗУ DivMMC.
uint8_t* pentagon_rom_block();

// Единица на выводе - хост в сбросе: на плате линию инвертирует 74HCT04,
// за ним диод (сброс на шине двунаправленный).
inline void assert_host_reset() {
    gpio_put(kPinResetN, 1);
}
inline void release_host_reset() {
    gpio_put(kPinResetN, 0);
}

// --- Плагинная шина ---
// Порты протокола и свои порты. Путь один на все режимы: детектор порта,
// склейщик и общий ответчик rom_serve. Без DivMMC этот путь и поднимает
// шину, с ним - его поднимает эмуляция ПЗУ.

void plugin_ports_init(machine::protocol::HostProtocol& protocol);

// --- Свои порты поверх шины ---
//
// Диспетчеризация по таблицам на 256 входов: добавить порт - заполнить
// ячейку, PIO, DMA и обе ISR не меняются. Так подключён эмулятор
// Z-Controller.
//
// Запись и чтение устроены по-разному. На запись обработчик зовётся
// постфактум - обычная функция. Ответ на чтение выдаёт PIO из таблицы
// готовых значений без процессора: к моменту ISR байт уже на шине.
// Значение кладётся в таблицу заранее, хук после чтения готовит
// следующее.
//
// Регистрации и ответы можно звать и до plugin_ports_init(): таблицы
// статические, init их не стирает.

using PortWriteFn = void (*)(uint8_t port, uint8_t data);

// Обработчик записи в порт. Вызывается из ISR: короткий и в SRAM
// (__not_in_flash_func).
void port_on_write(uint8_t port, PortWriteFn fn);

// Что ответить на следующее чтение порта. Значение ложится в ячейку ответа
// порта.
void port_set_read(uint8_t port, uint8_t value);

// Хук после состоявшегося чтения: здесь готовят ответ на следующее.
// Вызывается из ISR чтения - самого горячего места шины: только то, что
// укладывается в единицы микросекунд.
using PortReadFn = void (*)(uint8_t port);
void port_on_read_done(uint8_t port, PortReadFn fn);

// Счётчики с загрузки. Команды и данные считает dispatch_port_write, очередь
// записи - bus_wr_isr (все режимы). В ISR чтения счётчиков
// нет, чтобы не задерживать вход в следующее прерывание.
struct PioStats {
    uint32_t cmd_bytes = 0; // байтов в порт команд
    uint32_t dat_bytes = 0; // байтов в порт данных

    // Потерянные слова на записи: push noblock в ports.pio молча
    // выбрасывает слово при полной RX FIFO. Должен быть 0. Ненулевое - разбор
    // записи не успевает за процессором.
    uint32_t wr_fifo_overruns = 0;
};

// Копия счётчиков, накопительных с загрузки.
PioStats bus_stats();

// --- Эмуляция ПЗУ и памяти ---
// Путь, которым прошивка подставляет машине байты из своих страниц:
// чтение по цепочкам DMA, запись через PIO, трапы, порты DivMMC.
// Работает, когда настройками выбран DivMMC.

// Поднимает эмуляцию: таблица страниц, автоматы PIO, цепочки DMA,
// блокировка ПЗУ машины. Звать до выхода машины из сброса, если сброс
// разрешён.
void rom_emu_init();

// Время последнего чтения порта состояния (time_us_32): клиент хоста читает
// его в своём цикле без перерыва, пока он в плеере.
uint32_t host_status_read_us();
// Опрос очередей шины с Core0: отметки опоздания rom_serve (сколько байтов
// он не выставил на шину, потому что цикл чтения уже кончился - опоздание
// по цепочке DMA или лишний байт) и потери в очередях трапов (RXSTALL).
// Звать часто - в FIFO отметок помещается четыре, лишние теряются. Зовёт
// log_task (Core0), счёт печатает print_bus_health.
void bus_queues_poll();

// Линии хоста, фронты которых считает bus_queues_poll; индекс
// BusMeasurements::sig_edges.
enum class HostLine : uint8_t { Dos, Nmi, RomBlk, Reset, Count };
inline constexpr size_t kHostLines = static_cast<size_t>(HostLine::Count);
struct Edges {
    uint32_t fall;
    uint32_t rise;
};

// Замеры шины, которые снимает Core0 (bus_queues_poll). serve_late_full -
// опрос застал очередь отметок опоздания полной, число опозданий занижено.
// *_lost - несработавший вход или выход DivMMC; числа - опросов, заставших
// липкий флаг, а не слов.
struct BusMeasurements {
    // Порты протокола: что сейчас отвечается по портам команд и данных и
    // сколько байтов rom_serve не выставил.
    uint32_t port_tab_cmd; // запись s_porttab: адрес ячейки ответа, 0 - порт не наш
    uint32_t port_tab_dat;
    uint8_t port_val_cmd;
    uint8_t port_val_dat;
    uint32_t serve_late;
    uint32_t serve_late_full;
    uint32_t trap_lost;   // rom_trap: push noblock в полную RX
    uint32_t join_lost;   // TXOVER склейщика: DMA писал в полную TX
    uint32_t route_lost;  // TXOVER trap_route
    uint32_t detect_lost; // TXOVER детектора: слово варианта от трапа
    uint32_t join_stall;  // RXSTALL склейщика: стоял, слово ушло позже
    uint32_t route_stall;
    bool trdos;          // триггер TR-DOS заведён
    uint8_t trdos_level; // вывод DOS_N
    bool trdos_asserted; // флаг DOS
    // Фронты линий хоста (опросов с защёлкнутым фронтом). В простое
    // приращения нулевые; ненулевое без видимой причины - ложный переход или
    // помеха на линии.
    Edges sig_edges[kHostLines];
    // Очередь вариантов детектора: ожидания места ядром и чистки по сроку
    // (машина не читала память дольше kVariantWaitUs).
    uint32_t variant_waits;
    uint32_t variant_clears;
    // Худший проход bus_wr_isr: такты ядра (DWT) и слова за тот проход.
    uint32_t wr_isr_cyc_max;
    uint32_t wr_isr_cyc_drained;
};
BusMeasurements bus_measurements();

// Ответ на чтение порта, путь один на все режимы. Значение заранее лежит в
// таблице, процессор в цикле шины не участвует. Порт, которому ответ не
// ставили (или сняли port_release), не обслуживается: отвечает машина.
void port_answer(uint8_t port, uint8_t value);

// Страница ответов на 256 байт: байт выбирает старшая половина адреса.
// Выравнивание страницы - 256 байт, иначе отказ при установке. Страницу
// ведёт устройство; здесь запоминается только её адрес, поэтому
// перезаписывать её можно в любой момент - следующее чтение возьмёт новое.
void port_answer_page(uint8_t port, const uint8_t* page);

// Снять ответ порта: дальше на чтение отвечает машина.
void port_release(uint8_t port);

// Порты Beta Disk: только при DOS (режимы без DivMMC). Порт отвечает байтом
// ячейки устройства, вне DOS - прежним ответом; nullptr снимает. Чтение
// такого порта при DOS зовёт один хук на все порты, мимо port_on_read_done.
bool port_dos_cell(uint8_t port, const uint8_t* cell);
// То же на ходу, с пути шины: nullptr - при DOS порт молчит, отвечает
// машина. Только после port_dos_cell.
void port_dos_route(uint8_t port, const uint8_t* cell);
void port_dos_on_read_done(PortReadFn fn);
// Чтение порта при DOS держит /WAIT, где склейщик это умеет: fn(порт) - из
// обработчика шины, пока Z80 стоит; ответ - port_hold_answer, из
// обработчика или позже. Хук один на все порты, ставит его последний вызов.
bool port_dos_hold(uint8_t port, PortReadFn fn);
// То же для порта обычной таблицы (при DOS - и для его копии); хук тоже
// один на все такие порты. Снимает удержание port_answer.
bool port_hold(uint8_t port, PortReadFn fn);
void port_hold_answer(uint8_t v);
// /WAIT через SIO, где склейщик держать не умеет (всё, кроме TR-DOS): Z80
// встаёт на следующем цикле шины. ready - вывод у SIO (WIFI=1) и
// склейщика с удержанием нет.
bool wait_late_ready();
void wait_late(bool on);
// Машина сейчас стоит на /WAIT: поздний /WAIT или удержание склейщика.
bool port_hold_active();
// Что порт отвечает сейчас, для журнала: байт ячейки 0..255, или снят
// (kPortReleased - отвечает машина), или страница (kPortPaged).
inline constexpr int32_t kPortReleased = -1;
inline constexpr int32_t kPortPaged    = -2;
int32_t port_answer_state(uint8_t port);

} // namespace rp2350::hostlink
