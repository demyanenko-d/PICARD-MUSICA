// SPDX-License-Identifier: MIT
#pragma once

// Формат VGM: коды команд, поля заголовка, разряды частоты, строки тега
// GD3. Общее у плеера и у писателей журнала (чиптюн, KSS, SAP, SNDH).

#include <cstdint>

namespace soundsinth::vgm::fmt {

// Паузы журнала - в отсчётах этой частоты.
inline constexpr uint32_t kLogRate = 44100;

// Команды записи в чипы.
inline constexpr uint8_t kCmdSn2        = 0x30; // второй SN76489
inline constexpr uint8_t kCmdGg2        = 0x3f; // стерео Game Gear второго SN76489
inline constexpr uint8_t kCmdGg         = 0x4f; // стерео Game Gear
inline constexpr uint8_t kCmdSn         = 0x50;
inline constexpr uint8_t kCmdOpll       = 0x51; // YM2413
inline constexpr uint8_t kCmdOpn        = 0x55; // YM2203
inline constexpr uint8_t kCmdOpl2Second = 0xaa;
inline constexpr uint8_t kCmdOpl2       = 0x5a; // YM3812
inline constexpr uint8_t kCmdY8950      = 0x5c;
inline constexpr uint8_t kCmdOpl3       = 0x5e; // первый банк YMF262, второй - код на 1 больше
inline constexpr uint8_t kCmdAy         = 0xa0;
inline constexpr uint8_t kCmdNes        = 0xb4;
inline constexpr uint8_t kCmdPokey      = 0xbb;
inline constexpr uint8_t kCmdSaa        = 0xbd;
inline constexpr uint8_t kCmdScc        = 0xd2;
// Второй чип пары: у команд 0x51-0x5F код больше на 0x50, у команд
// 0xA0-0xBF - разряд 7 первого байта.
inline constexpr uint8_t kCmdSecondFm = 0x50;
inline constexpr uint8_t kSecondChip  = 0x80;
// Регистр 408A FDS (скорость огибающих) в команде kCmdNes.
inline constexpr uint8_t kNesFdsSpeed = 0x2a;
// Свои коды журнала эмулятора, в формате свободны.
inline constexpr uint8_t kCmdBeeper = 0x32; // разряд 7 - второй бипер, kBeeperHigh - уровень, 0-4 - фаза ступеньки в отсчёте
inline constexpr uint8_t kBeeperHigh = 0x40;
inline constexpr uint8_t kChipIdAy   = 0x12; // номер AY8910 в дополнительном заголовке
inline constexpr uint8_t kCmdSteDma  = 0xe2; // звук DMA Atari STE, пять байтов
inline constexpr uint8_t kCmdNesCart = 0x42; // регистр NesCart и значение
// Запись AY с фазой внутри отсчёта: регистр (разряд 7 - второй чип), значение,
// фаза 0..31 в 1/32 отсчёта. Пишут эмуляторы (.ay, SNDH, KSS) для регистров
// уровня: digi, SID-голоса и buzzer держатся на времени записи.
inline constexpr uint8_t kCmdAyPhase = 0xd9;
// SID: номер чипа << 5 | регистр, значение, такт внутри отсчёта журнала.
inline constexpr uint8_t kCmdSid = 0xda;
// Регистры AY, чья запись меняет уровень между кадрами: микшер, громкости,
// форма огибающей.
inline constexpr bool ay_level_reg(uint8_t reg) {
    return reg == 7 || reg == 8 || reg == 9 || reg == 10 || reg == 13;
}
// Паузы и конец журнала.
inline constexpr uint8_t kCmdWait        = 0x61; // число отсчётов - два байта
inline constexpr uint8_t kCmdWait60      = 0x62; // kWait60Samples отсчётов
inline constexpr uint8_t kCmdWait50      = 0x63; // kWait50Samples отсчётов
inline constexpr uint32_t kWait60Samples = 735;  // кадр 60 Гц
inline constexpr uint32_t kWait50Samples = 882;  // кадр 50 Гц
inline constexpr uint8_t kCmdEnd         = 0x66;
// Пауза 1..16 отсчётов - младший полубайт плюс один.
inline constexpr uint8_t kCmdWaitShort     = 0x70;
inline constexpr uint8_t kCmdWaitShortLast = 0x7f;
// Отсчёт из банка в ЦАП YM2612 (регистр kOpn2DacReg первого чипа) и пауза
// 0..15 отсчётов в младшем полубайте.
inline constexpr uint8_t kCmdOpn2Dac     = 0x80;
inline constexpr uint8_t kCmdOpn2DacLast = 0x8f;
inline constexpr uint8_t kCmdOpn2        = 0x52; // запись в первую половину YM2612
inline constexpr uint8_t kOpn2DacReg     = 0x2a;
inline constexpr uint8_t kCmdPcmSeek     = 0xe0; // позиция в банке ЦАП, четыре байта
// Блок данных: 0x67 0x66 вид, длина (разряд 31 - образ второго чипа), данные.
inline constexpr uint8_t kCmdDataBlock         = 0x67;
inline constexpr uint32_t kDataBlockHeadBytes  = 7;
inline constexpr uint32_t kDataBlockSizeMask   = 0x7fffffffu;
inline constexpr uint32_t kDataBlockSecondChip = 0x80000000u;
// Копия из банка в память чипа, длина команды 12.
inline constexpr uint8_t kCmdRamCopy = 0x68;

// Поля заголовка: смещение от начала файла.
inline constexpr uint32_t kHdrEof          = 0x04; // от самого поля
inline constexpr uint32_t kHdrVersion      = 0x08;
inline constexpr uint32_t kHdrSnClock      = 0x0c;
inline constexpr uint32_t kHdrOpllClock    = 0x10;
inline constexpr uint32_t kHdrGd3          = 0x14; // от самого поля
inline constexpr uint32_t kHdrSamples      = 0x18;
inline constexpr uint32_t kHdrLoop         = 0x1c; // от самого поля
inline constexpr uint32_t kHdrLoopSamples  = 0x20;
inline constexpr uint32_t kHdrRate         = 0x24;
inline constexpr uint32_t kHdrSnFeedback   = 0x28;
inline constexpr uint32_t kHdrSnWidth      = 0x2a;
inline constexpr uint32_t kHdrSnFlags      = 0x2b;
inline constexpr uint32_t kHdrData         = 0x34; // от самого поля
inline constexpr uint32_t kHdrMinBytes     = 0x40; // заголовок до 1.50 и начало данных у него
inline constexpr uint32_t kHdrOpnClock     = 0x44;
inline constexpr uint32_t kHdrOpl2Clock    = 0x50; // YM3812
inline constexpr uint32_t kHdrY8950Clock   = 0x58;
inline constexpr uint32_t kHdrOpl3Clock    = 0x5c;
inline constexpr uint32_t kHdrAyClock      = 0x74;
inline constexpr uint32_t kHdrAyType       = 0x78;
inline constexpr uint32_t kHdrAyFlags      = 0x79;
inline constexpr uint32_t kHdrVolume       = 0x7c;
inline constexpr uint32_t kHdrLoopBase     = 0x7e;
inline constexpr uint32_t kHdrLoopModifier = 0x7f;
inline constexpr uint32_t kHdrNesClock     = 0x84; // разряд 31 - FDS
inline constexpr uint32_t kHdrSccClock     = 0x9c;
inline constexpr uint32_t kHdrExtra        = 0xbc; // дополнительный заголовок, от самого поля
inline constexpr uint32_t kHdrSaaClock     = 0xc8;
// Свои поля, в формате свободны.
inline constexpr uint32_t kHdrBeeperClock  = 0xe4;
inline constexpr uint32_t kHdrSteDmaClock  = 0xe8;
inline constexpr uint32_t kHdrPokeyHwClock = 0xec;
inline constexpr uint32_t kHdrNesCartClock = 0xf4;
inline constexpr uint32_t kHdrNesCartChips = 0xf8; // байт: чипы, как в заголовке NSF
inline constexpr uint32_t kHdrSidKind      = 0xf9; // байт: чипов SID - 1, с разряда 2 - какие из них 6581
inline constexpr uint32_t kHdrSidClock     = 0xfc;
// Журналы проекта (1.71): отсчётов затухания в конце трека; 0 - плеер считает сам.
inline constexpr uint32_t kHdrTrackFade = 0xf0;

inline constexpr uint32_t kVersion171  = 0x171;
inline constexpr uint8_t kAyTypeAy8910 = 0x00;
inline constexpr uint8_t kAyTypeYm2149 = 0x10;
inline constexpr uint8_t kAyType8930   = 0x03;
// Команда SAA журналов проекта (.ay SAM): разряд 5 байта регистра - только
// запись адреса (24/25 тактуют огибающую), разряд 6 - только данные в
// защёлкнутый адрес. Без них - пара адрес + данные, как в VGM.
inline constexpr uint8_t kSaaAddressOnly = 0x20;
inline constexpr uint8_t kSaaDataOnly    = 0x40;
inline constexpr uint8_t kAyType8914     = 0x04;
inline constexpr uint8_t kAyFlagLegacy   = 0x01; // выход по таблице AY
inline constexpr uint8_t kAyFlagSingle   = 0x02; // каналы на одном выходе
inline constexpr uint8_t kAyFlagPin26    = 0x10; // вывод 26 в нуле: вход делится на два
// Признаки SN76489 (kHdrSnFlags, с версии 1.51).
inline constexpr uint8_t kSnFlagFreq0Max = 0x01;
inline constexpr uint8_t kSnFlagNegate   = 0x02;
inline constexpr uint8_t kSnFlagNoDiv8   = 0x08;

// Разряды поля частоты: 30 - пара чипов; 31 - по чипу: вариант чипа, у
// POKEY стерео пары, у своих бипера и DMA STE - чип заведён заранее.
inline constexpr uint32_t kClockDual  = 1u << 30;
inline constexpr uint32_t kClockBit31 = 1u << 31;
inline constexpr uint32_t kClockMask  = kClockDual - 1u;

// Строки тега GD3; у названия, игры, системы и автора следом то же
// по-японски.
inline constexpr uint32_t kGd3Fields = 11;
inline constexpr uint8_t kGd3Title   = 0;
inline constexpr uint8_t kGd3Game    = 2;
inline constexpr uint8_t kGd3System  = 4;
inline constexpr uint8_t kGd3Author  = 6;
inline constexpr uint8_t kGd3Date    = 8;
inline constexpr uint8_t kGd3Ripper  = 9;
inline constexpr uint8_t kGd3Notes   = 10;

} // namespace soundsinth::vgm::fmt
