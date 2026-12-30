// SPDX-License-Identifier: MIT
#pragma once

// Карта аппаратных ресурсов RP2350: блоки PIO, автоматы, каналы DMA,
// приоритеты прерываний.
//
// Ресурсы кончаются молча. Захват лишнего автомата роняет чужой явный
// захват по panic, и плата встаёт без строки в лог. Поэтому раскладка
// в одном месте, включая звук.
//
// --- Блоки PIO ---
//
//   pio0   DivMMC - детектор чтения памяти (SM0), сборка адреса (SM1),
//          трапы (SM2); TR-DOS - отдача ПЗУ навигатора и отметка выборки;
//          своё ПЗУ - отдача и вход в DOS; только порты - сторож сброса.
//          ROM_BLK_N ведут rom_detect и rom_join (DivMMC) и отдача
//          навигатора (TR-DOS), при своём ПЗУ - SIO.
//   pio1   всё, что выставляет байт: пины D0..D7 и BUFF_OE_N привязаны к
//          блоку, а привязка у PIO блочная. Детектор портов (SM0), захват
//          записей (SM1), выдача байта (SM2).
//   pio2   звук и port_join (с TR-DOS - port_join_hold); DivMMC - trap_join
//          и trap_route; TR-DOS - trdos_gate и dos_drive (вывод DOS_N);
//          своё ПЗУ - paging_filter (фильтр 7FFD) и dos_drive. Все автоматы
//          по остатку.
//
// Звуку нужен отдельный блок: i2s_out (GPIO 44-46) требует
// pio_set_gpio_base(16), настройка блочная, а шинные автоматы читают
// пины ниже 16 (MREQ 7, WR 4, RD 5, M1 3, A0..A7 8-15, BUFF_OE_N 2).
// pioasm проставляет .used_gpio_ranges, SDK сверяет их с базой блока при
// загрузке программы. Занятость инструкций считать по .pio.h.
//
// --- Порядок захвата ---
//
// Кто берёт автомат по явному номеру, обязан успеть раньше тех, кто
// зовёт pio_claim_unused_sm, иначе номер уводят и явный захват падает по
// panic. Явные захваты: автомат выдачи байта, детекторы памяти, детектор
// портов, захват записей, трапы. По остатку: звук.
//
// --- Каналы DMA ---
//
// Всего 16, все по остатку: порты - три, звук - два (ping/pong); DivMMC -
// ещё четыре на чтение памяти (таблица страниц и байт, по паре на
// уровень) и семь на трапы; TR-DOS - два на ПЗУ навигатора; своё ПЗУ -
// пять; только порты - канал выдачи байта. Занятость в лог не печатается.

#include "hardware/pio.h"

namespace rp2350::hostlink {
// Окно 8 КБ адресов Z80: ПЗУ DivMMC и навигатора на 0x0000-0x1FFF, банк их
// ОЗУ на 0x2000-0x3FFF.
inline constexpr uint32_t kZ80BankBytes = 0x2000u;
} // namespace rp2350::hostlink

// ОЗУ DivMMC, 16 банков по 8 КБ: верх SRAM, адрес задаёт скрипт компоновщика.
// Граница 64 КБ; банки 8-15 при Beta Disk платы заняты его кодом и данными.
extern "C" uint8_t bus_divmmc_ram[16][rp2350::hostlink::kZ80BankBytes];
// Код Beta Disk - в тех банках: SOUNDSINTH_BDI_CODE.
// Таблицы шины и ПЗУ DivMMC: массив в своей секции .busmem.<имя>; порядок
// секций и выравнивание держит скрипт компоновщика.
#define SOUNDSINTH_BUSMEM(name) __attribute__((section(".busmem." name)))

namespace rp2350::hostlink {

// --- Автоматы по блокам ---

// pio0: детектор чтения и сборка адреса (ведут только ROM_BLK_N), трапы
// DivMMC. TR-DOS с ПЗУ машины и своё ПЗУ Пентагона с DivMMC и друг с другом
// не бывают: блок у них один, номера автоматов общие.
inline PIO const kPioDetect          = pio0;
inline constexpr uint kSmRomDetect   = 0;
inline constexpr uint kSmRomJoin     = 1;
inline constexpr uint kSmRomTrap     = 2; // трапы DivMMC по выборке команды
inline constexpr uint kSmTrdosNav    = 0; // TR-DOS: отдача ПЗУ навигатора
inline constexpr uint kSmTrdosFetch  = 1; // TR-DOS: отметка выборки
inline constexpr uint kSmPentagonRom = 0; // своё ПЗУ: отдача
inline constexpr uint kSmDosEnter    = 1; // своё ПЗУ: вход в DOS

// pio1: выдача байта (пины данных и OE_N привязаны к этому блоку) и
// наблюдатели - только читают пины, ничего не выставляют.
inline PIO const kPioServe          = pio1;
inline PIO const kPioWatch          = pio1;
inline constexpr uint kSmPortDetect = 0; // детектор чтения порта
inline constexpr uint kSmBusWrite   = 1; // захват записей в память и в порты
inline constexpr uint kSmServe      = 2;

// pio2: звук; решатель DOS, вывод DOS_N и прочие - по остатку.
inline PIO const kPioAudio = pio2;

// --- Приоритеты прерываний ---
//
// Меньше число - выше приоритет. Порядок задан сроками: у каждого
// обработчика свой запас до момента, когда Z80 защёлкнет байт.
//
//   0x00  doorbell записи настроек перед перезагрузкой: не возвращается
//   0x40  запись в порт: байт уже на шине, состояние пора менять
//   0x60  чтение порта состоялось: байт ушёл переносом DMA задолго до
//         входа сюда, обработчик готовит следующий
//   0x80  звук и будильник сна Core1: их прерывать можно
//   0xA0  поток Beta Disk: ядро ВГ93
//   0xC0  USB-хост: ниже звука, ответ машине на чтение порта USB не ждёт
//
// 0x80 равен configMAX_SYSCALL_INTERRUPT_PRIORITY (порог BASEPRI
// планировщика): 0x80 и больше FreeRTOS маскирует в критических секциях,
// меньше - никогда. Шинные обработчики стоят выше
// порога намеренно и не маскируются ни одной критической секцией.

inline constexpr uint8_t kIrqPrioDoorbell = 0x00; // сохранение настроек с Core1 (PICO_HIGHEST_IRQ_PRIORITY)
inline constexpr uint8_t kIrqPrioBusWr    = 0x40; // запись в порт
inline constexpr uint8_t kIrqPrioPortRd   = 0x60; // чтение порта состоялось
inline constexpr uint8_t kIrqPrioRelaxed  = 0x80; // звук, будильник сна Core1
inline constexpr uint8_t kIrqPrioBdi      = 0xa0; // поток Beta Disk: ядро ВГ93
inline constexpr uint8_t kIrqPrioUsb      = 0xc0; // контроллер USB-хоста
static_assert(kIrqPrioDoorbell < kIrqPrioBusWr && kIrqPrioBusWr < kIrqPrioPortRd && kIrqPrioPortRd < kIrqPrioRelaxed && kIrqPrioRelaxed < kIrqPrioBdi &&
                  kIrqPrioBdi < kIrqPrioUsb,
              "the interrupt priority ladder is doorbell, bus write, port read, audio (and UART1 of Wi-Fi), Beta Disk, USB");

// --- Флаги блока pio0 (TR-DOS и своё ПЗУ) ---
//
// Номера флагов IRQ блока pio0; в .pio они же под своими .define, равенство
// проверяет bus_setup.cpp.
inline constexpr uint kPio0IrqFetch        = 3; // выборка из окна BDI (TR-DOS)
inline constexpr uint kPio0IrqNav          = 4; // навигатор образов поднят
inline constexpr uint kPio0IrqDos          = 5; // DOS включён
inline constexpr uint kPio0IrqPagingLocked = 6; // порт 7FFD закрыт
inline constexpr uint kPio0IrqRom48        = 7; // ПЗУ 48

// --- Линии DMA_IRQ ---
//
// Индексы для dma_irqn_* и DMA_IRQ_NUM. Линия 3 свободна.
inline constexpr uint kDmaIrqIndexAudio   = 0; // завершения каналов I2S
inline constexpr uint kDmaIrqIndexPortRd  = 1; // чтение порта состоялось
inline constexpr uint kDmaIrqIndexFeWatch = 2; // любое чтение порта машиной

// --- Выводы вне шины ---
//
// Выводы шины - в hostlink/bus.h (0-15, 24-31, 34-37, 47); здесь
// остальные, чтобы пересечение было видно в одном месте.
inline constexpr uint kPinPsramCs = PICO_PSRAM_CS_PIN; // функция GPIO_FUNC_XIP_CS1
inline constexpr uint kPinDebugTx = 32;                // UART0 отладки
inline constexpr uint kPinDebugRx = 33;
inline constexpr uint kPinEspTx   = 38; // UART1 модуля Wi-Fi
inline constexpr uint kPinEspRx   = 39;
// Карта на SPI1, по таблице функций pico-sdk (io_bank0.h):
//   GPIO40 SPI1_RX   - вывод 7 карты, DAT0 (MISO)
//   GPIO41 SPI1_SS_N - вывод 2, CD/DAT3 (CS), ведётся как обычный GPIO
//   GPIO42 SPI1_SCLK - вывод 5, CLK
//   GPIO43 SPI1_TX   - вывод 3, CMD (MOSI)
inline constexpr uint kPinSdMiso = 40;
inline constexpr uint kPinSdCs   = 41;
inline constexpr uint kPinSdSck  = 42;
inline constexpr uint kPinSdMosi = 43;
// I2S: база side-set - BCK (бит 0), WS - бит 1, соседний вывод.
inline constexpr uint kPinI2sData = 44;
inline constexpr uint kPinI2sBck  = 45;
inline constexpr uint kPinI2sWs   = 46;
static_assert(kPinI2sWs == kPinI2sBck + 1, "side-set drives BCK and WS on adjacent pins");
// Окно выводов блока звука pio2 (32 вывода от базы): I2S на 44-46 и
// DOS_N склейщика видны с базой 16. Одно значение на всех в блоке.
inline constexpr uint kAudioPioGpioBase = 16;
static_assert(kPinI2sData >= kAudioPioGpioBase && kPinI2sBck >= kAudioPioGpioBase && kPinI2sWs < kAudioPioGpioBase + 32u,
              "the I2S pins are within the PIO block window");

} // namespace rp2350::hostlink
