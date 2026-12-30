// SPDX-License-Identifier: MIT
#pragma once

// Хранение настроек в двух блоках флеша.
//
// Блоки пишутся по очереди: читаются оба, берётся годный с большим
// счётчиком, новый уходит в соседний со счётчиком на единицу больше. Так
// износ размазывается на два блока, а обрыв записи не уносит прежние
// настройки - они целы в соседнем.
//
// Блок считается годным, когда сходятся подпись, номер формата и сумма.

#include <cstdint>

#include "machine/config/config.h"

namespace machine::config {

// Размер блока - гранула стирания флеша, 4 КБ. Занято около 3 КБ, из
// них 2.2 КБ - запись геймпадов.
inline constexpr uint32_t kStoreBlockBytes = 4096;
inline constexpr uint32_t kStoreBlockCount = 2;

// 'SSCF' младшим байтом вперёд.
inline constexpr uint32_t kStoreMagic = 0x46435353u;

struct StoreHeader {
    uint32_t magic;
    uint16_t format;
    uint16_t bytes;   // сколько байт настроек лежит следом за заголовком
    uint32_t counter; // растёт на единицу с каждой записью
    uint32_t crc;     // по формату, длине, счётчику и настройкам
};
static_assert(sizeof(StoreHeader) == 16, "the block header is fixed by the format number");

inline constexpr uint32_t kPayloadOffset = sizeof(StoreHeader);

// Расширение - следом за неподвижной частью: записи "номер, длина,
// данные" под своей суммой. В заголовок блока оно не входит: прошивка,
// которая его не знает, читает только неподвижную часть.
//
// SSX1 младшим байтом вперёд.
inline constexpr uint32_t kExtMagic = 0x31585353u;

struct ExtHeader {
    uint32_t magic;
    uint16_t bytes; // длина записей следом
    uint16_t reserved;
    uint32_t crc; // по записям
};
static_assert(sizeof(ExtHeader) == 12, "the extension header is frozen");

// Что удалось понять про блок.
struct BlockInfo {
    bool valid       = false;
    uint32_t counter = 0;
};

BlockInfo block_inspect(const uint8_t* page);

// Настройки из годного блока. false - блок не годен, settings не трогается.
bool block_read(const uint8_t* page, Settings& settings);

// Геймпады (профили, системные кнопки, модификаторы) - запись 23 как есть,
// не в Settings: 2.2 КБ в SRAM ради редактора, а плате хватает указателя
// во флеш. Длины kPadSystemBytes и kPadEntriesBytes - у прошивок без
// модификаторов и без системных кнопок.
// Раскладка - hid::PadStore (сверка в machine/config/config_apply.cpp):
// kPadStoreEntries записей, у каждой заголовок и kPadStoreProfiles
// профилей; за ними системные кнопки и модификаторы тех же записей.
inline constexpr uint16_t kPadRecord        = 23;
inline constexpr uint32_t kPadStoreEntries  = 5;
inline constexpr uint32_t kPadStoreProfiles = 3;
inline constexpr uint32_t kPadEntriesBytes  = kPadStoreEntries * (8u + kPadStoreProfiles * 73u);
inline constexpr uint32_t kPadSystemBytes   = kPadEntriesBytes + kPadStoreEntries * 8u;
inline constexpr uint32_t kPadStoreBytes    = kPadSystemBytes + kPadStoreEntries * (1u + kPadStoreProfiles * 72u);

// Записи геймпадов в годном блоке, nullptr - блок не годен или записи нет.
// bytes_out - длина записи: kPadStoreBytes, kPadSystemBytes или kPadEntriesBytes.
const uint8_t* block_pads(const uint8_t* page, uint32_t* bytes_out = nullptr);
// То же из годного блока с большим счётчиком.
const uint8_t* store_pads(const uint8_t* page0, const uint8_t* page1, uint32_t* bytes_out = nullptr);

// Сопряжённые устройства Bluetooth - запись 26 как есть, раскладка -
// net::bt::BondStore (сверка в ports/rp2350/usb/bt_host.cpp). Длина
// kBtBondsBytes - у прошивок без верхнего ряда клавиатур.
inline constexpr uint16_t kBtRecord     = 26;
inline constexpr uint32_t kBtBondsBytes = 8u * 56u;
inline constexpr uint32_t kBtStoreBytes = kBtBondsBytes + 8u * 12u * 2u;
const uint8_t* block_bt(const uint8_t* page, uint32_t* bytes_out = nullptr);
const uint8_t* store_bt(const uint8_t* page0, const uint8_t* page1, uint32_t* bytes_out = nullptr);

// Собрать блок целиком: заголовок, настройки, запас единицами - как у
// стёртой флеш-памяти, чтобы запись не меняла лишних ячеек. pads -
// pad_bytes байт или nullptr: записи геймпадов в блоке не будет; запись
// короче kPadStoreBytes добивается нулями. Чтобы геймпады пережили запись,
// сюда передают их из нынешнего блока; bt (bt_bytes байт) - так же.
void block_build(uint8_t* page, const Settings& s, uint32_t counter, const uint8_t* pads = nullptr, uint32_t pad_bytes = kPadStoreBytes,
                 const uint8_t* bt = nullptr, uint32_t bt_bytes = kBtStoreBytes);

// Какой из блоков брать: 0, 1 или -1, если годных нет. При равных
// счётчиках берётся первый - такого быть не должно, но выбор определён.
int store_pick(const uint8_t* page0, const uint8_t* page1);

// В какой блок писать следующий и с каким счётчиком. Годных нет - пишем в
// нулевой с единицы.
struct NextWrite {
    uint32_t slot    = 0;
    uint32_t counter = 1;
};
NextWrite store_next(const uint8_t* page0, const uint8_t* page1);

} // namespace machine::config
