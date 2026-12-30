// SPDX-License-Identifier: MIT
#include "machine/config/config_store.h"

#include <cstddef>
#include <cstring>

#include "util/crc32.h"

namespace machine::config {
namespace {

// Сумма считается по заголовку без подписи и без самой суммы, а следом по
// настройкам. Подпись в неё не входит: она и так сверяется отдельно, а
// формат, длина и счётчик - входят, иначе порча заголовка прошла бы мимо.
uint32_t block_crc(const StoreHeader& h, const uint8_t* payload) {
    uint32_t crc = util::kCrc32Init;
    crc          = util::crc32_update(crc, reinterpret_cast<const uint8_t*>(&h.format), sizeof(h.format));
    crc          = util::crc32_update(crc, reinterpret_cast<const uint8_t*>(&h.bytes), sizeof(h.bytes));
    crc          = util::crc32_update(crc, reinterpret_cast<const uint8_t*>(&h.counter), sizeof(h.counter));
    return util::crc32_update(crc, payload, h.bytes);
}

bool header_of(const uint8_t* page, StoreHeader& out) {
    if (page == nullptr) return false;
    std::memcpy(&out, page, sizeof(out));
    if (out.magic != kStoreMagic) return false;
    if (out.format != kFormatVersion) return false;
    // Короче нынешнего блок писала прошивка, у которой полей было меньше:
    // читается он целиком, недостающие остаются умолчаниями. Длиннее -
    // писала прошивка новее нас, и что в лишних байтах, мы не знаем.
    if (out.bytes > kLegacyBytes) return false;
    if (out.bytes == 0) return false;
    return out.crc == block_crc(out, page + kPayloadOffset);
}

// Поля за неподвижной частью: номер записи и место в Settings. Номера не
// переиспользуются: запись, которую прошивка не знает, пропускается.
// Номера 3, 4, 5, 8, 19, 20, 24, 25 - снятые поля, в сохранённых блоках они
// ещё лежат. 23 - геймпады (kPadRecord), 26 - сопряжённые Bluetooth
// (kBtRecord), не в Settings.
// Байтами: номер меньше 32, смещение и длина - в пределах Settings.
struct Record {
    uint8_t id;
    uint8_t offset;
    uint8_t size;
};
static_assert(sizeof(Settings) <= 255, "a record offset and size fit a byte");
// clang-format off
// Записи, которых нет в блоке прежней прошивки: выбор выводится из
// неподвижной части.
constexpr uint16_t kRecDivmmcCard1 = 15;
constexpr uint16_t kRecZcontroller = 17;

constexpr Record kRecords[] = {
    {1, offsetof(Settings, joy_8bit), sizeof(Settings::joy_8bit)},
    {2, offsetof(Settings, joy_keys), sizeof(Settings::joy_keys)},
    {6, offsetof(Settings, wifi_ssid), sizeof(Settings::wifi_ssid)},
    {7, offsetof(Settings, wifi_pass), sizeof(Settings::wifi_pass)},
    {9, offsetof(Settings, mod_interpolation), sizeof(Settings::mod_interpolation)},
    {10, offsetof(Settings, sd_speed), sizeof(Settings::sd_speed)},
    {11, offsetof(Settings, ay_emulation), sizeof(Settings::ay_emulation)},
    {12, offsetof(Settings, ay_stereo), sizeof(Settings::ay_stereo)},
    {13, offsetof(Settings, stop_music_on_reset), sizeof(Settings::stop_music_on_reset)},
    {14, offsetof(Settings, saa1099), sizeof(Settings::saa1099)},
    {kRecDivmmcCard1, offsetof(Settings, divmmc_card1), sizeof(Settings::divmmc_card1)},
    {16, offsetof(Settings, divmmc_card2), sizeof(Settings::divmmc_card2)},
    {kRecZcontroller, offsetof(Settings, zcontroller), sizeof(Settings::zcontroller)},
    {18, offsetof(Settings, dac), sizeof(Settings::dac)},
    {21, offsetof(Settings, psram_clock), sizeof(Settings::psram_clock)},
    {22, offsetof(Settings, psram_rxdelay), sizeof(Settings::psram_rxdelay)},
    {27, offsetof(Settings, volume), sizeof(Settings::volume)},
};
// clang-format on

// Номер записи - разряд маски ext_read.
constexpr bool record_ids_fit_mask() {
    for (const Record& k : kRecords) {
        if (k.id >= 32u) return false;
    }
    return true;
}
static_assert(record_ids_fit_mask(), "a record id is a bit of a 32-bit mask");

struct RecordHeader {
    uint16_t id;
    uint16_t bytes;
};
static_assert(sizeof(RecordHeader) == 4, "the record header is frozen");

constexpr uint32_t kExtOffset = kPayloadOffset + kLegacyBytes;
constexpr uint32_t kExtData   = kExtOffset + sizeof(ExtHeader);

// Обойти записи расширения: f(номер, данные, длина). Пусто, когда не
// сошлась подпись или сумма; неподвижная часть от этого не зависит - у
// блока старой прошивки расширения нет, а настройки в нём годные.
template <class F>
void ext_walk(const uint8_t* page, F f) {
    ExtHeader e{};
    std::memcpy(&e, page + kExtOffset, sizeof(e));
    if (e.magic != kExtMagic || e.bytes > kStoreBlockBytes - kExtData) return;
    if (e.crc != util::crc32_update(util::kCrc32Init, page + kExtData, e.bytes)) return;
    uint32_t at = 0;
    while (at + sizeof(RecordHeader) <= e.bytes) {
        RecordHeader r{};
        std::memcpy(&r, page + kExtData + at, sizeof(r));
        at += sizeof(r);
        if (r.bytes > e.bytes - at) return;
        f(r.id, page + kExtData + at, r.bytes);
        at += r.bytes;
    }
}

// Записи расширения - в поля. Возвращает маску прочитанных: бит на номер
// записи.
uint32_t ext_read(const uint8_t* page, Settings& out) {
    auto* const dst = reinterpret_cast<uint8_t*>(&out);
    uint32_t seen   = 0;
    ext_walk(page, [dst, &seen](uint16_t id, const uint8_t* data, uint16_t bytes) {
        for (const Record& k : kRecords) {
            if (k.id != id) continue;
            // Короче нынешней запись писала прошивка с меньшей таблицей:
            // хвост остаётся умолчанием. Длиннее - лишнее отбрасывается.
            std::memcpy(dst + k.offset, data, bytes < k.size ? bytes : k.size);
            if (bytes != 0) seen |= 1u << id;
        }
    });
    return seen;
}

void ext_build(uint8_t* page, const Settings& s, const uint8_t* pads, uint32_t pad_bytes, const uint8_t* bt, uint32_t bt_bytes) {
    const auto* const src = reinterpret_cast<const uint8_t*>(&s);
    uint32_t at           = 0;
    for (const Record& k : kRecords) {
        const RecordHeader r{k.id, k.size};
        std::memcpy(page + kExtData + at, &r, sizeof(r));
        std::memcpy(page + kExtData + at + sizeof(r), src + k.offset, k.size);
        at += sizeof(r) + k.size;
    }
    if (pads != nullptr) {
        const RecordHeader r{kPadRecord, static_cast<uint16_t>(kPadStoreBytes)};
        std::memcpy(page + kExtData + at, &r, sizeof(r));
        std::memcpy(page + kExtData + at + sizeof(r), pads, pad_bytes);
        std::memset(page + kExtData + at + sizeof(r) + pad_bytes, 0, kPadStoreBytes - pad_bytes);
        at += sizeof(r) + kPadStoreBytes;
    }
    if (bt != nullptr) {
        const RecordHeader r{kBtRecord, static_cast<uint16_t>(kBtStoreBytes)};
        std::memcpy(page + kExtData + at, &r, sizeof(r));
        std::memcpy(page + kExtData + at + sizeof(r), bt, bt_bytes);
        std::memset(page + kExtData + at + sizeof(r) + bt_bytes, 0, kBtStoreBytes - bt_bytes);
        at += sizeof(r) + kBtStoreBytes;
    }
    ExtHeader e{};
    e.magic = kExtMagic;
    e.bytes = static_cast<uint16_t>(at);
    e.crc   = util::crc32_update(util::kCrc32Init, page + kExtData, at);
    std::memcpy(page + kExtOffset, &e, sizeof(e));
}

constexpr uint32_t records_bytes() {
    uint32_t n = 0;
    for (const Record& k : kRecords) {
        n += sizeof(RecordHeader) + k.size;
    }
    return n;
}
static_assert(kExtData + records_bytes() + 2u * sizeof(RecordHeader) + kPadStoreBytes + kBtStoreBytes <= kStoreBlockBytes, "the records fit the block");

// Счётчик 32-битный и когда-нибудь перевернётся: сравнение по разности со
// знаком это переживает.
bool newer(uint32_t a, uint32_t b) {
    return static_cast<int32_t>(a - b) > 0;
}

} // namespace

BlockInfo block_inspect(const uint8_t* page) {
    BlockInfo info;
    StoreHeader h{};
    if (!header_of(page, h)) return info;
    info.valid   = true;
    info.counter = h.counter;
    return info;
}

bool block_read(const uint8_t* page, Settings& settings) {
    StoreHeader h{};
    if (!header_of(page, h)) return false;
    // Поверх умолчаний, а не на пустое место: у короткого блока хвост полей
    // остаётся тем, чем пришёл.
    settings = kSettingsDefaults;
    std::memcpy(&settings, page + kPayloadOffset, h.bytes);
    // Устройства карты - записями. В блоке прежней прошивки их нет, выбор
    // выводится из неподвижной части: носитель DivMMC при DISKSYS=DIVMMC,
    // флаг и носитель Z-Controller.
    const uint32_t seen = h.bytes == kLegacyBytes ? ext_read(page, settings) : 0u;
    constexpr auto kOff = static_cast<uint8_t>(Media::None);
    if ((seen & (1u << kRecDivmmcCard1)) == 0) {
        settings.divmmc_card1 = settings.disksys == static_cast<uint8_t>(DiskSys::DivMmc) ? settings.legacy_divmmc_media : kOff;
    }
    if ((seen & (1u << kRecZcontroller)) == 0) settings.zcontroller = settings.legacy_zcontroller != 0 ? settings.legacy_zcontroller_media : kOff;
    settings_clamp(settings);
    return true;
}

const uint8_t* block_pads(const uint8_t* page, uint32_t* bytes_out) {
    StoreHeader h{};
    if (!header_of(page, h) || h.bytes != kLegacyBytes) return nullptr;
    const uint8_t* found = nullptr;
    uint32_t len         = 0;
    ext_walk(page, [&found, &len](uint16_t id, const uint8_t* data, uint16_t n) {
        if (id != kPadRecord || (n != kPadStoreBytes && n != kPadSystemBytes && n != kPadEntriesBytes)) return;
        found = data;
        len   = n;
    });
    if (bytes_out != nullptr) *bytes_out = len;
    return found;
}

const uint8_t* block_bt(const uint8_t* page, uint32_t* bytes_out) {
    StoreHeader h{};
    if (!header_of(page, h) || h.bytes != kLegacyBytes) return nullptr;
    const uint8_t* found = nullptr;
    uint32_t len         = 0;
    ext_walk(page, [&found, &len](uint16_t id, const uint8_t* data, uint16_t n) {
        if (id != kBtRecord || (n != kBtStoreBytes && n != kBtBondsBytes)) return;
        found = data;
        len   = n;
    });
    if (bytes_out != nullptr) *bytes_out = len;
    return found;
}

void block_build(uint8_t* page, const Settings& s, uint32_t counter, const uint8_t* pads, uint32_t pad_bytes, const uint8_t* bt, uint32_t bt_bytes) {
    // Единицы, а не нули: стёртая флеш-память состоит из единиц, и запас
    // блока тогда пишется "как есть", не меняя ни одной ячейки.
    std::memset(page, 0xff, kStoreBlockBytes);
    StoreHeader h{};
    h.magic   = kStoreMagic;
    h.format  = kFormatVersion;
    h.bytes   = kLegacyBytes;
    h.counter = counter;
    std::memcpy(page + kPayloadOffset, &s, kLegacyBytes);
    ext_build(page, s, pads, pad_bytes < kPadStoreBytes ? pad_bytes : kPadStoreBytes, bt, bt_bytes < kBtStoreBytes ? bt_bytes : kBtStoreBytes);
    h.crc = block_crc(h, page + kPayloadOffset);
    std::memcpy(page, &h, sizeof(h));
}

int store_pick(const uint8_t* page0, const uint8_t* page1) {
    const BlockInfo a = block_inspect(page0);
    const BlockInfo b = block_inspect(page1);
    if (a.valid && b.valid) return newer(b.counter, a.counter) ? 1 : 0;
    if (a.valid) return 0;
    if (b.valid) return 1;
    return -1;
}

const uint8_t* store_pads(const uint8_t* page0, const uint8_t* page1, uint32_t* bytes_out) {
    const int cur = store_pick(page0, page1);
    return cur < 0 ? nullptr : block_pads(cur == 0 ? page0 : page1, bytes_out);
}

const uint8_t* store_bt(const uint8_t* page0, const uint8_t* page1, uint32_t* bytes_out) {
    const int cur = store_pick(page0, page1);
    return cur < 0 ? nullptr : block_bt(cur == 0 ? page0 : page1, bytes_out);
}

NextWrite store_next(const uint8_t* page0, const uint8_t* page1) {
    NextWrite next;
    const int cur = store_pick(page0, page1);
    if (cur < 0) return next; // годных нет: нулевой блок, счётчик с единицы
    const BlockInfo info = block_inspect(cur == 0 ? page0 : page1);
    next.slot            = cur == 0 ? 1u : 0u;
    next.counter         = info.counter + 1u;
    return next;
}

} // namespace machine::config
