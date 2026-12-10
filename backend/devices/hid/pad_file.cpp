// SPDX-License-Identifier: MIT
#include "devices/hid/pad_file.h"

#include <cstdio>
#include <cstring>

#include "util/crc32.h"

namespace devices::hid {

namespace {

constexpr uint8_t kMagic[4]   = {'J', 'M', 'A', 'P'};
constexpr uint8_t kSetVersion = 1;

// Набор из одних байтов: на него указывают прямо во флеше, без копии.
constexpr uint8_t kXboxFile[] = {
#include "devices/hid/pad_preset_xbox.inc"
};
static_assert(alignof(PadSet) == 1, "the set is read in place");

// Сумма файла проверяется один раз: 0 - не проверен, 1 - годен, 2 - нет.
uint8_t s_xbox_state = 0;

// Заголовок с версией и данные длиной bytes; сумма - по данным.
bool file_ok(const uint8_t* in, uint32_t n, uint8_t version, uint32_t bytes) {
    if (n != kPadFileHeader + bytes || std::memcmp(in, kMagic, sizeof(kMagic)) != 0 || in[4] != version) return false;
    const uint32_t crc = in[8] | (uint32_t{in[9]} << 8) | (uint32_t{in[10]} << 16) | (uint32_t{in[11]} << 24);
    return crc == util::crc32(in + kPadFileHeader, bytes);
}

} // namespace

bool pad_file_check(const uint8_t* in, uint32_t n) {
    return file_ok(in, n, kPadFileVersion, sizeof(PadOne));
}

void pad_file_build(const PadOne& o, PadKind kind, uint8_t* out) {
    std::memcpy(out, kMagic, sizeof(kMagic));
    out[4] = kPadFileVersion;
    out[5] = static_cast<uint8_t>(kind);
    out[6] = 0;
    out[7] = 0;
    std::memcpy(out + kPadFileHeader, &o, sizeof(o));
    const uint32_t crc = util::crc32(out + kPadFileHeader, sizeof(o));
    for (uint32_t i = 0; i < 4; ++i) {
        out[8 + i] = static_cast<uint8_t>(crc >> (8 * i));
    }
}

bool pad_file_read(const uint8_t* in, uint32_t n, PadOne& o) {
    if (!pad_file_check(in, n)) return false;
    std::memcpy(&o, in + kPadFileHeader, sizeof(o));
    return true;
}

void pad_file_name(PadKind kind, uint8_t profile, char* out) {
    const char* base = kind == PadKind::Xbox ? "xbox" : kind == PadKind::Ds3 || kind == PadKind::Ds4 || kind == PadKind::DualSense ? "ps2" : "hid";
    std::snprintf(out, kPadFileNameMax, "%s-%u.jmap", base, profile + 1u);
}

const PadSet* pad_preset(PadKind kind) {
    if (kind != PadKind::Xbox) return nullptr;
    if (s_xbox_state == 0) s_xbox_state = file_ok(kXboxFile, sizeof(kXboxFile), kSetVersion, sizeof(PadSet)) ? 1 : 2;
    return s_xbox_state == 1 ? reinterpret_cast<const PadSet*>(kXboxFile + kPadFileHeader) : nullptr;
}

} // namespace devices::hid
