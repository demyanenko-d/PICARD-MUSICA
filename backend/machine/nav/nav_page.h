// SPDX-License-Identifier: MIT
#pragma once

// Страница обмена навигатора образов с платой: начало банка ОЗУ навигатора,
// у Z80 - 0x2000. Запрос (req, cmd, arg) пишет навигатор, ответ - плата:
// запрос новый, пока ack не равен req; ответ готов, когда плата приравняла
// ack к req. Раскладка повторена в ПЗУ навигатора.
//
// Строка списка: байт вида (nav::Kind в kRowKindMask, kRowLockedBit,
// kRowMarkedBit), затем имя в CP866 с нулём в конце: у файла и образа
// расширение колонкой справа, длинное имя обрезано с ~.
//
// Окно 0x2000 переключает запись в kBankPort: 0 - N0 (эта страница,
// переменные и стек ПЗУ), 1 - N1 (сохранённый экран с kSaveScreen). Байт
// kBank каждого банка - его номер: плата держит его в обоих, по нему ПЗУ
// видит, что окно переключилось.

#include <cstdint>

namespace machine::nav::page {

inline constexpr uint32_t kMagic        = 0; // подпись kMagicBytes, плата
inline constexpr uint8_t kMagicBytes[4] = {'N', 'A', 'V', '1'};
inline constexpr uint32_t kReq          = 4; // навигатор: счётчик запросов
inline constexpr uint32_t kCmd          = 5;
inline constexpr uint32_t kArgLo        = 6; // номер пункта, младший байт
inline constexpr uint32_t kArgHi        = 7;
static_assert(kArgHi == kArgLo + 1, "the item number is little-endian 16 bits");
inline constexpr uint32_t kArgDrive = 8; // Mount: kArgDriveMask, kArgReadOnlyBit
inline constexpr uint32_t kAck      = 9; // плата: = req по готовности
inline constexpr uint32_t kResult   = 10;
inline constexpr uint32_t kLevel    = 11; // Level: где стоит навигатор
inline constexpr uint32_t kCount    = 12; // пунктов в списке, 2 байта
inline constexpr uint32_t kFirst    = 14; // номер пункта первой строки окна, 2 байта
inline constexpr uint32_t kPort7ffd = 16; // плата: последняя запись в 7FFD
inline constexpr uint32_t kBank     = 17; // номер банка в окне
inline constexpr uint32_t kCursor   = 18; // плата: пункт под курсор при Moved, 2 байта
inline constexpr uint32_t kMarked   = 20; // плата: отмечено файлов, 2 байта
inline constexpr uint32_t kMarkedKb = 22; // плата: их место на диске, КБ, 2 байта
inline constexpr uint32_t kFlags    = 24; // плата: разряды kFlag*
inline constexpr uint32_t kRunPort  = 25; // плата, Run: 7FFD на время куска
inline constexpr uint32_t kRunDest  = 26; // плата, Run: адрес куска, 2 байта
inline constexpr uint32_t kRunLen   = 28; // плата, Run: длина куска, 2 байта
inline constexpr uint32_t kDriveRw  = 30; // плата: разряд d - образ в дисководе d для записи
inline constexpr uint32_t kTitle    = 32; // том и путь
inline constexpr uint32_t kDrives   = 96; // имена вставленных образов A..D
inline constexpr uint32_t kRows     = 160;

// Байт kLevel. Значения - раскладка страницы, ПЗУ навигатора читает их
// числами.
enum class Level : uint8_t { Top = 0, Dir = 1, Recent = 2, Files = 3 };

inline constexpr uint32_t kTitleBytes     = 64;
inline constexpr uint32_t kDriveNameBytes = 16;
static_assert(kTitle + kTitleBytes <= kDrives && kDrives + 4 * kDriveNameBytes <= kRows, "the title and four drive names fit their fields");
inline constexpr uint32_t kRowCount   = 32;
inline constexpr uint32_t kRowBytes   = 34;            // вид, 32 знака во всю ширину экрана, ноль
inline constexpr uint32_t kRowText    = kRowBytes - 2; // знаков строки
inline constexpr uint32_t kRowDirText = kRowText - 2;  // каталог: 2 знака - под скобки, которые рисует ПЗУ
inline constexpr uint32_t kEnd        = kRows + kRowCount * kRowBytes;
// Run, последний кусок: регистры программы в порядке снятия со стека -
// AF', BC', DE', HL', IX, BC, DE, HL, AF, IY по 2 байта, затем SP (2), I,
// R, IM, IFF (0 - DI, 1 - EI), бордюр, 7FFD.
inline constexpr uint32_t kRunRegs      = kEnd;
inline constexpr uint32_t kRunRegsBytes = 28;
// Смещения регистров в kRunRegs.
enum RunReg : uint32_t {
    Af2    = 0,
    Bc2    = 2,
    De2    = 4,
    Hl2    = 6,
    Ix     = 8,
    Bc     = 10,
    De     = 12,
    Hl     = 14,
    Af     = 16,
    Iy     = 18,
    Sp     = 20,
    I      = 22,
    R      = 23,
    Im     = 24,
    Iff    = 25,
    Border = 26,
    Port   = 27,
};
static_assert(Port + 1 == kRunRegsBytes, "the register block matches the page");
// Выбранный образ (picked) для заголовка диалога, по ширине его строки.
inline constexpr uint32_t kPicked      = kRunRegs + kRunRegsBytes;
inline constexpr uint32_t kPickedBytes = 24;
static_assert(kPicked + kPickedBytes <= 0x800, "navigator variables and stack live above the page");
// Run: данные куска - в N1 с этого места (у Z80 0x2800), не длиннее kRunChunk.
// Сохранённый экран там же: после первого куска программы он не нужен.
inline constexpr uint32_t kRunData  = 0x800;
inline constexpr uint32_t kRunChunk = 0x1000;
static_assert(kRunData > kBank && kRunData + kRunChunk < 0x1fff, "a chunk keeps clear of the bank byte and of 0x3FFF: reading it takes the navigator ROM away");
inline constexpr uint32_t kKindImage  = 3;     // вид строки ниже него - вход, с него - образ или файл
inline constexpr uint32_t kKindFile   = 5;     // файл: отмечается в набор
inline constexpr uint32_t kKindEntry  = 6;     // файл каталога образа: программа - пункт запуска
inline constexpr uint32_t kSaveScreen = 0x100; // N1: 6912 Б экрана 5
inline constexpr uint32_t kBankPort   = 0xe3;

inline constexpr uint8_t kArgDriveMask     = 0x03; // байт kArgDrive: дисковод 0..3
inline constexpr uint8_t kArgReadOnlyBit   = 0x80;
inline constexpr uint8_t kArgEmulatorOnBit = 0x01; // Emulator: включить
inline constexpr uint8_t kArgRunBit        = 0x40; // Files: сразу запуск boot или единственной программы
inline constexpr uint8_t kRowLockedBit     = 0x80; // байт вида строки: войти нельзя
inline constexpr uint8_t kRowMarkedBit     = 0x40; // файл отмечен
inline constexpr uint8_t kRowKindMask      = 0x3f;

// Байт kFlags.
inline constexpr uint8_t kFlagExt     = 0x01; // TRDOS EXT BDI: эмулятор включается из навигатора
inline constexpr uint8_t kFlagEmuOn   = 0x02; // эмулятор включён
inline constexpr uint8_t kFlagReset   = 0x04; // плата может сбросить машину (RESET_SIGNAL)
inline constexpr uint8_t kFlagWaiting = 0x08; // смена эмулятора ждёт сброса машины

enum Cmd : uint8_t {
    Open   = 1, // вход по NMI: последний каталог или верхний уровень
    Window = 2, // окно строк с пункта arg
    Enter  = 3, // пункт arg: вход или выбор образа
    Back   = 4,
    Mount  = 5, // выбранный образ - в дисковод
    Eject  = 6, // дисковод arg_drive пуст
    Leave  = 7, // выход из навигатора
    Mark   = 8, // отметка файла arg: поставить или снять
    Unmark = 9, // снять все отметки
    // Диск TR-DOS из отмеченных файлов - в дисковод; отметок нет - из файла arg.
    MountSet = 10,
    // EXT BDI: эмулятор включить (разряд 0 kArgDrive) - сразу, ответ Ok; или
    // выключить - ответ Reset (плата сейчас сбросит машину) или Wait
    // (сбросить её должен пользователь), выключение - на сбросе.
    Emulator = 11,
    // Запуск файла picked (Enter ответил Program): кусок arg - данные в N1
    // с kRunData, kRunDest, kRunLen, kRunPort. С куска 0 - разбор файла.
    Run = 12,
    // Каталог образа picked (Level::Files): файлы TR-DOS, программы на
    // бейсике - пункты запуска. С kArgRunBit - сразу запуск boot или
    // единственной программы (ответ Program, список прежний); программ
    // несколько - Choose; без kArgRunBit - Moved.
    // Запуск - из дисковода A, режим - kArgReadOnlyBit.
    Files = 13,
};

enum Result : uint8_t {
    Ok      = 0,
    Moved   = 1, // список сменился: окно с начала
    Image   = 2, // выбран образ: спросить дисковод
    Reset   = 3, // Emulator: машина сейчас будет сброшена
    Wait    = 4, // Emulator: сброса нет в настройках - ждать, пока сбросят
    Program = 5, // Enter, Files: план запуска готов - сразу Run
    Last    = 6, // Run: последний кусок, регистры в kRunRegs
    // Files: в списке только программы, окно с начала; Enter пункта - запуск
    // (список - прежний), Back - отказ.
    Choose = 7,
    Fail   = 0x80,
    // Отказы отметки (Mark, MountSet).
    TooLong = 0x81, // файл пуст или длиннее 255 секторов
    TooMany = 0x82, // отмечено 128 файлов
    NoRoom  = 0x83, // на диске в 1 МБ нет места
    // Отказы сборки диска (MountSet); kCursor - файл, на котором она встала.
    NoFile    = 0x84, // файл не открылся
    Fragments = 0x85, // файл или весь набор лежит на носителе слишком многими кусками
    Locked    = 0x86, // Run, Enter, Files: 7FFD закрыт, банки 128K или ПЗУ 48 не выбрать
    NoBasic   = 0x87, // Files с kArgRunBit: в образе нет программы на бейсике
};

} // namespace machine::nav::page
