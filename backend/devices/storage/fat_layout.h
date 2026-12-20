// SPDX-License-Identifier: MIT
#pragma once

// Раскладка FAT на диске: смещения полей загрузочного сектора (BPB),
// FSINFO, таблицы разделов MBR и заголовка GPT. Одни имена на читателей и
// писателя тома.

#include <cstdint>

namespace devices::storage {

// BPB: общие поля FAT16/FAT32, затем хвосты каждого. Метка - 11 знаков.
inline constexpr uint32_t kBpbBytesPerSec = 11;
inline constexpr uint32_t kBpbSecPerClus  = 13;
inline constexpr uint32_t kBpbReserved    = 14;
inline constexpr uint32_t kBpbNumFats     = 16;
inline constexpr uint32_t kBpbRootEntries = 17;
inline constexpr uint32_t kBpbTotal16     = 19;
inline constexpr uint32_t kBpbMedia       = 21;
inline constexpr uint32_t kBpbFatSize16   = 22;
inline constexpr uint32_t kBpbSecPerTrack = 24;
inline constexpr uint32_t kBpbHeads       = 26;
inline constexpr uint32_t kBpbHidden      = 28;
inline constexpr uint32_t kBpbTotal32     = 32;
inline constexpr uint32_t kBpbLabel16     = 43;
inline constexpr uint32_t kBpbFatSize32   = 36;
inline constexpr uint32_t kBpbRootClus32  = 44;
inline constexpr uint32_t kBpbFsInfo32    = 48;
inline constexpr uint32_t kBpbBackup32    = 50;
inline constexpr uint32_t kBpbDrive32     = 64;
inline constexpr uint32_t kBpbBootSig32   = 66; // 0x29: дальше том и метка
inline constexpr uint32_t kBpbVolId32     = 67;
inline constexpr uint32_t kBpbLabel32     = 71;
inline constexpr uint32_t kBpbFsType32    = 82; // "FAT32   "
inline constexpr uint32_t kBpbLabelBytes  = 11;

// FSINFO: подписи в начале, перед счётчиком и в конце.
inline constexpr uint32_t kFsiLeadSig   = 0;
inline constexpr uint32_t kFsiStructSig = 484;
inline constexpr uint32_t kFsiFree      = 488;
inline constexpr uint32_t kFsiNext      = 492;
inline constexpr uint32_t kFsiTrailSig  = 508;
inline constexpr uint32_t kFsiLead      = 0x41615252u;
inline constexpr uint32_t kFsiStruct    = 0x61417272u;
inline constexpr uint32_t kFsiTrail     = 0xaa550000u;

// MBR: подпись диска, таблица из четырёх записей, подпись 0x55 0xAA.
inline constexpr uint32_t kMbrDiskId           = 440;
inline constexpr uint32_t kMbrPartitionTable   = 446;
inline constexpr uint32_t kMbrPartitionCount   = 4;
inline constexpr uint32_t kMbrEntryBytes       = 16;
inline constexpr uint32_t kMbrEntryChsFirst    = 1;
inline constexpr uint32_t kMbrEntryType        = 4;
inline constexpr uint32_t kMbrEntryChsLast     = 5;
inline constexpr uint32_t kMbrEntryFirstSector = 8;
inline constexpr uint32_t kMbrEntrySectorCount = 12;
inline constexpr uint32_t kMbrSignature        = 510; // 0x55, 0xaa
// Типы записи MBR: расширенный раздел (CHS, LBA, Linux) и защитный GPT.
inline constexpr uint8_t kMbrTypeExtChs        = 0x05u;
inline constexpr uint8_t kMbrTypeExtLba        = 0x0fu;
inline constexpr uint8_t kMbrTypeExtLinux      = 0x85u;
inline constexpr uint8_t kMbrTypeGptProtective = 0xeeu;

// Заголовок GPT (сектор 1) и его записи; 64-битные поля - младшая
// половина, старшая по +4.
inline constexpr uint32_t kGptTableLba      = 72;
inline constexpr uint32_t kGptCount         = 80;
inline constexpr uint32_t kGptEntryBytes    = 84;
inline constexpr uint32_t kGptEntryFirst    = 32;
inline constexpr char kGptSignature[]       = "EFI PART"; // 8 знаков в начале сектора 1
inline constexpr uint32_t kGptMinEntryBytes = 128;

// Запись каталога, 32 байта: имя 8.3, атрибуты, регистр имени, время и
// дата создания, доступа и записи, кластер (старшая и младшая половины),
// размер.
inline constexpr uint32_t kDirEntryBytes = 32;
inline constexpr uint32_t kDirNameBytes  = 11;
inline constexpr uint32_t kDirAttr       = 11;
inline constexpr uint32_t kDirCase       = 12;
inline constexpr uint32_t kDirCrtDate    = 16;
inline constexpr uint32_t kDirAccDate    = 18;
inline constexpr uint32_t kDirClusterHi  = 20;
inline constexpr uint32_t kDirWrtDate    = 24;
inline constexpr uint32_t kDirClusterLo  = 26;
inline constexpr uint32_t kDirSize       = 28;
inline constexpr uint8_t kAttrVolume     = 0x08;
inline constexpr uint8_t kAttrDir        = 0x10;
inline constexpr uint8_t kAttrLongName   = 0x0f;
// Запись длинного имени: номер части (kLfnLast у последней), сумма имени
// 8.3, 13 знаков UTF-16 по kLfnChars.
inline constexpr uint32_t kLfnChecksum = 13;
inline constexpr uint8_t kLfnLast      = 0x40;
inline constexpr uint32_t kLfnChars    = 13;
// Разряды kDirCase: строчные имя и расширение (NT).
inline constexpr uint8_t kCaseLowerName = 0x08;
inline constexpr uint8_t kCaseLowerExt  = 0x10;
// Первый байт имени: 0xE5 - запись удалена, настоящий 0xE5 пишется 0x05.
inline constexpr uint8_t kDirDeleted   = 0xe5;
inline constexpr uint8_t kDirEscapedE5 = 0x05;

// Значения в FAT: 28 разрядов у FAT32 (старшие 4 - резерв), 16 у FAT16.
// Плохой кластер, начало конца цепочки (EOC - от него и выше), конец
// цепочки, который пишет плата; в записи 1 - признак чистого тома.
inline constexpr uint32_t kFat32Mask   = 0x0fffffffu;
inline constexpr uint32_t kFat32Bad    = 0x0ffffff7u;
inline constexpr uint32_t kFat32Eoc    = 0x0ffffff8u;
inline constexpr uint32_t kFat32EocMax = 0x0fffffffu;
inline constexpr uint32_t kFat32Clean  = 0x08000000u;
inline constexpr uint32_t kFat16Bad    = 0xfff7u;
inline constexpr uint32_t kFat16Eoc    = 0xfff8u;
inline constexpr uint32_t kFat16Clean  = 0x8000u;
// Тип FAT по числу кластеров данных (спецификация Microsoft).
inline constexpr uint32_t kFat12MaxClusters = 4085;
inline constexpr uint32_t kFat16MaxClusters = 65525;

} // namespace devices::storage
