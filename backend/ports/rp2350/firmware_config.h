// SPDX-License-Identifier: MIT
#pragma once

// Ключи сборки прошивки RP2350: раскладка флеша, шина и устройства,
// диагностика. Ядро их не читает. Значения под #ifndef переопределяются
// через -D.

// --- Флеш и банк ---

// Банк инструментов для .mid - своя область флеша с 2 МБ, а не часть образа:
// банк меняется редко, а запись по SWD вместе с ним шла бы минуту. Банку
// 14 МБ из 16, читается через XIP.
#define SOUNDSINTH_BANK_FLASH_OFFSET (2u * 1024u * 1024u)

// Конец области прошивки, сверху вниз: настройки (8 КБ, 2040 КБ), два
// своих ПЗУ по 64 КБ (1912 КБ), ПЗУ DivMMC 8 КБ (1904 КБ), ударные YM2608
// 8 КБ (1896 КБ), оглавление областей 4 КБ (1892 КБ). Образ прошивки обязан
// кончаться ниже оглавления; то же число - в ld/memory_ram.incl.
#define SOUNDSINTH_ROM_INDEX_FLASH_OFFSET  (1892u * 1024u)
#define SOUNDSINTH_RHYTHM_ROM_FLASH_OFFSET (1896u * 1024u)
#define SOUNDSINTH_DIVMMC_ROM_FLASH_OFFSET (1904u * 1024u)
#define SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET  (1912u * 1024u)
#define SOUNDSINTH_ROM_SLOT_BYTES          (64u * 1024u)

// --- Шина и устройства ---

// Порты шины Z80: состояние и команды, данные. Совпадают с
// BUS_PORT_CMD/BUS_PORT_DAT клиента шины на стороне Z80 - разойдутся,
// обмен встанет молча. A0=1, A1=1, A5=1: мимо ULA, 7FFD/1FFD/DFFD/FFFD, AY
// и Kempston; различаются A2. Конфликт один - VV55 у ZX Profi.
#ifndef SOUNDSINTH_BUS_PORT_CMD
#define SOUNDSINTH_BUS_PORT_CMD 0x63
#endif
#ifndef SOUNDSINTH_BUS_PORT_DAT
#define SOUNDSINTH_BUS_PORT_DAT 0x67
#endif

// Ловушка на 0x3D00-0x3DFF - вход BDI. На настоящем железе окно
// перехватывает ПЗУ TR-DOS; у нас безусловно: любая выборка в окне
// подставляет наш банк вместо памяти машины. Ловится всё окно, а не две
// точки входа: betadisk.sys ставит обработчики где угодно в окне. Цена: в
// машине без Beta Disk процессор после NMI идёт по 3D00, 3D01 и дальше как
// по NOP. 0 - окно не ловится, остаются прочие точки входа DivMMC.
#ifndef SOUNDSINTH_DIVMMC_TRDOS_TRAP
#define SOUNDSINTH_DIVMMC_TRDOS_TRAP 1
#endif

// --- Диагностика ---

// След переключений DivMMC: кольцо в памяти, не обнуляемой при старте, и
// его печать при следующей загрузке. По нему видно, что делал esxDOS перед
// тем, как машина встала, - по счётчикам это неразличимо.
//
// Выключен по умолчанию. Включённый стоит 1032 байта SRAM и 440 мс каждой
// загрузки: 128 строк на 115200, а до планировщика печать блокирующая.
// Включать на время разбора падения.
#ifndef SOUNDSINTH_DIVMMC_TRACE
#define SOUNDSINTH_DIVMMC_TRACE 0
#endif

// Замер сборки кадра I2S: вместо музыки на выход идёт узор, круговорот
// буферов сохранён (как смотреть - у s_phase_test в audio/i2s_sink.cpp).
// Выключен по умолчанию.
#ifndef SOUNDSINTH_RP2350_I2S_PHASE_TEST
#define SOUNDSINTH_RP2350_I2S_PHASE_TEST 0
#endif
