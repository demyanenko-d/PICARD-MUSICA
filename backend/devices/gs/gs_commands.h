// SPDX-License-Identifier: MIT
#pragma once

// Коды команд GS, внутренние порты и таблицы узнанных заливок: общее для
// частей GsDevice. Только для них, не для внешних пользователей.

#include <cstdint>

#include "devices/gs/gs_device.h"

namespace devices::gs {

// Коды команд по руководству GS v1.04 ред.006.
inline constexpr uint8_t kCmdResetFlags = 0x00u;
// Прямой вывод в ЦАП и громкости, #01..#0B.
inline constexpr uint8_t kCmdSetSilence      = 0x01u;
inline constexpr uint8_t kCmdSetLowVolume    = 0x02u;
inline constexpr uint8_t kCmdSetHighVolume   = 0x03u;
inline constexpr uint8_t kCmdSetE3Bits       = 0x04u;
inline constexpr uint8_t kCmdOutVolumePort   = 0x05u;
inline constexpr uint8_t kCmdSendToDac       = 0x06u;
inline constexpr uint8_t kCmdSendToDacVol    = 0x07u;
inline constexpr uint8_t kCmdResetFlags2     = 0x08u; // то же, что #00
inline constexpr uint8_t kCmdSetByteVolume   = 0x09u;
inline constexpr uint8_t kCmdDacOutput       = 0x0au;
inline constexpr uint8_t kCmdDacAndVolume    = 0x0bu;
inline constexpr uint8_t kCmdOutPort         = 0x10u;
inline constexpr uint8_t kCmdInPort          = 0x11u;
inline constexpr uint8_t kCmdOutPort0        = 0x12u;
inline constexpr uint8_t kCmdJump            = 0x13u;
inline constexpr uint8_t kCmdLoadBlock       = 0x14u;
inline constexpr uint8_t kCmdGetBlock        = 0x15u;
inline constexpr uint8_t kCmdPoke            = 0x16u;
inline constexpr uint8_t kCmdPeek            = 0x17u;
inline constexpr uint8_t kCmdLoadDe          = 0x18u;
inline constexpr uint8_t kCmdPokeDe          = 0x19u;
inline constexpr uint8_t kCmdPeekDe          = 0x1au;
inline constexpr uint8_t kCmdIncDe           = 0x1bu;
inline constexpr uint8_t kCmdPoke20          = 0x1cu;
inline constexpr uint8_t kCmdPeek20          = 0x1du;
inline constexpr uint16_t kPeek20Base        = 0x2000u; // #1D читает 0x2000 + аргумент
inline constexpr uint8_t kCmdTotalRam        = 0x20u;
inline constexpr uint8_t kCmdFreeRam         = 0x21u;
inline constexpr uint8_t kCmdPages           = 0x23u;
inline constexpr uint8_t kCmdModuleVolume    = 0x2au;
inline constexpr uint8_t kCmdFxMasterVolume  = 0x2bu;
inline constexpr uint8_t kCmdSetCurFx        = 0x2eu;
inline constexpr uint8_t kCmdLoadModule      = 0x30u;
inline constexpr uint8_t kCmdModuleVolumeAlt = 0x35u; // тот же #2A другим кодом
inline constexpr uint8_t kCmdDataOn          = 0x36u; // положить в регистр вывода 0xff
inline constexpr uint8_t kCmdReinit          = 0x37u;
inline constexpr uint8_t kCmdLoadFx          = 0x38u; // сэмпл эффекта, беззнаковый
inline constexpr uint8_t kCmdPlayFx          = 0x39u;
inline constexpr uint8_t kCmdStopFx          = 0x3au;
inline constexpr uint8_t kCmdFxVolume        = 0x3du;
inline constexpr uint8_t kCmdLoadFxExt       = 0x3eu; // он же со знаком при аргументе #01
// Параметры текущего сэмпла, #40..#49. #43, #44 и #4A..#4F зарезервированы
// руководством и остаются неопознанными.
inline constexpr uint8_t kCmdFxNote          = 0x40u;
inline constexpr uint8_t kCmdFxVolumeOne     = 0x41u;
inline constexpr uint8_t kCmdFxFinetune      = 0x42u;
inline constexpr uint8_t kCmdFxPriority      = 0x45u;
inline constexpr uint8_t kCmdFxSeekFirst     = 0x46u;
inline constexpr uint8_t kCmdFxSeekLast      = 0x47u;
inline constexpr uint8_t kCmdFxLoopBegin     = 0x48u;
inline constexpr uint8_t kCmdFxLoopEnd       = 0x49u;
inline constexpr uint8_t kCmdSongPosition    = 0x60u;
inline constexpr uint8_t kCmdPatternPosition = 0x61u;
inline constexpr uint8_t kCmdMixPosition     = 0x62u;
inline constexpr uint8_t kCmdPlayerMode      = 0x6au;
inline constexpr uint8_t kCmdRelooper        = 0x6bu;
inline constexpr uint8_t kCmdStreamOpen      = 0xd1u;
inline constexpr uint8_t kCmdStreamClose     = 0xd2u;
inline constexpr uint8_t kCmdWarmReset       = 0xf3u;
inline constexpr uint8_t kCmdColdReset       = 0xf4u;
inline constexpr uint8_t kCmdBusyOn          = 0xf5u;
inline constexpr uint8_t kCmdBusyOff         = 0xf6u;
inline constexpr uint8_t kCmdGetHx           = 0xf7u;

// Команды залитого проигрывателя MIDI (блоба), #00..#04. Коды пересекаются
// с набором прошивки: пока блоб работает, их разбирает он.
inline constexpr uint8_t kMidiCmdFrame = 0x00u; // порция байт очередного кадра
inline constexpr uint8_t kMidiCmdState = 0x01u; // блок состояния, следующий код - аргумент
inline constexpr uint8_t kMidiCmdReady = 0x02u; // готовность; в обычном наборе - Set low volume
inline constexpr uint8_t kMidiCmdNames = 0x03u; // список имён дорожек
inline constexpr uint8_t kMidiCmdInfo  = 0x04u; // справка о файле

// Внутренние порты карты.
inline constexpr uint8_t kInnerPortMask = GsDevice::kInnerPortCount - 1u;
static_assert((GsDevice::kInnerPortCount & kInnerPortMask) == 0, "the number of internal ports is a power of two");
inline constexpr uint8_t kInnerPortPages             = 0x00u;
inline constexpr uint8_t kInnerPortCommand           = 0x01u;
inline constexpr uint8_t kInnerPortData              = 0x02u;
inline constexpr uint8_t kInnerPortOut               = 0x03u;
inline constexpr uint8_t kInnerPortStatus            = 0x04u;
inline constexpr uint8_t kInnerPortClearCommand      = 0x05u;
inline constexpr uint8_t kInnerPortVolume4           = 0x09u;
inline constexpr uint8_t kInnerPortDataFromPages     = 0x0au;
inline constexpr uint8_t kInnerPortCommandFromVolume = 0x0bu;
// Биты, которые читают #0A и #0B.
inline constexpr uint8_t kPagesDataBit     = 0x01u; // порт #00, D0
inline constexpr uint8_t kVolumeCommandBit = 0x20u; // порт #09, D5

inline constexpr uint8_t kHxBusyBit = 0x80u; // регистр HX (#F7), D7

// Ответ #62: биты 7-6 - младшие два бита позиции, биты 5-0 - строка.
inline constexpr uint8_t kMixOrderBits = 0x03u;
inline constexpr uint8_t kMixOrderLsb  = 6;
inline constexpr uint8_t kMixRowMask   = 0x3fu;

// Длина хвоста #14/#15: LEN.H, ADR.L, ADR.H (LEN.L - аргумент до кода).
inline constexpr uint8_t kBlockTailBytes = 3;
// Длина хвоста #48/#49: LEN.M и LEN.H (LEN.L - аргумент до кода).
inline constexpr uint8_t kLoopTailBytes = 2;

// Прямой запуск сэмпла в названный канал, #80-#9B, шестнадцать кодов: биты 0-1 -
// канал, бит 3 - следом нота, бит 4 - следом громкость.
inline constexpr uint8_t kDirectPlayMask = 0xe4u;
inline constexpr uint8_t kDirectPlayCode = 0x80u;
// Смена ноты и громкости канала на лету, #A0-#A3 и #A8-#AB. Значение -
// аргументом до кода, хвоста нет; бит 3 выбирает, что меняется.
inline constexpr uint8_t kChannelSetMask      = 0xf4u;
inline constexpr uint8_t kChannelSetCode      = 0xa0u;
inline constexpr uint8_t kChannelSetVolumeBit = 0x08u; // #A8-#AB - громкость, #A0-#A3 - нота
inline constexpr uint8_t kWithNoteBit         = 0x08u;
inline constexpr uint8_t kWithVolumeBit       = 0x10u;
inline constexpr uint8_t kDirectChanMask      = 0x03u;
// Старший байт начала петли #FF означает "петли нет" - так пишет руководство.
inline constexpr uint8_t kLoopOffHigh = 0xffu;

// Переменные ПЗУ карты, которые читает софт: версия и значения ОЗУ, которые
// ПЗУ GS 1.04 и 1.05a пишет при инициализации. Z-Player 4.1 читает #4151 и
// при нуле ждёт бит данных вечно.
struct RomVar {
    uint16_t addr;
    uint8_t value;
};
// Строка на адрес: это запись замера ПЗУ, и сверять её с картой надо
// построчно. Форматтер иначе собирает все записи в одну строку.
// clang-format off
inline constexpr RomVar kRomVars[] = {
    // Версия прошивки 1.08; нули дали бы 0.00, какой нет ни у одной карты.
    {0x0004u, kRomVersionHigh},
    {0x0005u, kRomVersionLow},
    {0x409fu, 0x0fu},
    {0x40a4u, 0x40u},
    {0x4151u, 0xc3u},
};
// clang-format on

// Память карты не эмулируется: известные переменные ПЗУ - из таблицы,
// остальное - ноль.
inline uint8_t mem_peek(uint16_t addr) {
    for (const RomVar& v : kRomVars) {
        if (v.addr == addr) return v.value;
    }
    return 0;
}

// Значение команды с потолком: карта режет аргумент, а не отвергает.
constexpr uint8_t clamp_u8(uint8_t v, uint8_t max) {
    return v > max ? max : v;
}

// Слово из младшего и старшего байта хвоста.
constexpr uint16_t make_word(uint8_t lo, uint8_t hi) {
    return static_cast<uint16_t>(lo | (hi << 8));
}

// Счётчик гистограммы команд насыщается.
inline constexpr uint8_t kHistMax = 0xffu;

// Узнанные программы, которые плеер заливает в карту. Процессора карты нет,
// залитый код не исполняется: программа опознаётся по сумме и длине, а
// вместо неё отдаётся то же, что отдала бы она. Суммы сняты с исходников
// Z-Player, восстановленных побайтно.
struct BlobAnswer {
    uint32_t crc;
    uint16_t len;
    uint8_t bytes; // сколько байт ответа
    uint8_t low;   // первый
    uint8_t high;  // второй, если bytes == 2
};

// Частота карты, которую мы о себе объявляем: у классической GS 12 МГц.
inline constexpr uint8_t kDeclaredClockMhz = 12;

// Резидент плеера: отвечает на свои команды и живёт, пока не придёт чужая.
// Три разных тела на всю линейку Z-Player, назначение одно.
struct ResidentBlob {
    uint32_t crc;
    uint16_t len;
};
inline constexpr ResidentBlob kResidentBlobs[] = {
    {0x5111d33du, 188}, // 3.1
    {0x8f6c6b6bu, 370}, // 3.2f, 3.3, 3.4
    {0x050898d8u, 428}, // 4.0, 4.1, 5.0, 5.1
};

inline constexpr BlobAnswer kBlobAnswers[] = {
    // Замер тактовой частоты, версии 4.0 и 4.1: один байт - частота в МГц.
    {0xdf9a53b5u, 125, 1, kDeclaredClockMhz, 0},
    // Он же в 5.0 и 5.1: два байта счёта, младший вперёд. Цикл откалиброван
    // так, что счёт равен мегагерцам.
    {0x678b0a0bu, 103, 2, kDeclaredClockMhz, 0},
    // Проба регистра настроек клона (внутренний порт #0F). Ноль значит
    // "регистра нет", то есть карта не NeoGS; дальше плеер проверяет шлейф
    // командой #10 и печатает Classic. Без ответа он читает остаток
    // регистра вывода и по ненулевому объявляет нас NeoGS.
    {0x0fa4c7a8u, 64, 1, 0x00u, 0},
    // Проба процессора: #FF - КМОП Z84C, то есть настоящая карта. По #00
    // плеер печатает Z084 и считает, что запущен под эмулятором.
    {0xc0f282c7u, 15, 1, 0xffu, 0},
};

// Проигрыватель MIDI 5.0 и 5.1: 2356 байт по #5000. Семь байт плеер правит под
// файл; в сумму они идут нулём, и сумма у обеих версий одна. Прочие заливки
// короче самого раннего из этих мест.
inline constexpr uint16_t kMidiPatchOffsets[] = {0x62du, 0x62eu, 0x63cu, 0x76bu, 0x7bcu, 0x853u, 0x854u};
inline constexpr uint8_t kMidiPatchCount      = static_cast<uint8_t>(sizeof(kMidiPatchOffsets) / sizeof(kMidiPatchOffsets[0]));
// Номера мест в kMidiPatchOffsets.
inline constexpr uint8_t kPatchDivisionLo = 0; // #62D - разрешение, младший
inline constexpr uint8_t kPatchDivisionHi = 1; // #62E - разрешение, старший
inline constexpr uint8_t kPatchUnknown    = 2; // #63C
inline constexpr uint8_t kPatchFirstTrack = 3; // #76B - смещение первой дорожки
inline constexpr uint8_t kPatchTrackCount = 4; // #7BC - число дорожек
inline constexpr uint8_t kPatchLengthLo   = 5; // #853 - длина файла, младший
inline constexpr uint8_t kPatchLengthHi   = 6; // #854 - длина файла, старший
static_assert(kMidiPatchCount == 7, "one name per patched place");
inline constexpr uint16_t kMidiBlobLen = 2356;
inline constexpr uint32_t kMidiBlobCrc = 0x5502a4f0u;

// Ответ на пробу #02, пока файл не разобран: ненулевое плеер понимает как
// "карты нет" и уходит без MIDI; ноль без готовых таблиц подвесил бы его.
inline constexpr uint8_t kMidiNotReady = 0xffu;
// Конец порции кадра у команды #00.
inline constexpr uint8_t kMidiFrameEnd = 0xffu;

} // namespace devices::gs
