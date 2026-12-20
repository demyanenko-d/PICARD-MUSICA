// SPDX-License-Identifier: MIT
#include "devices/hid/pad_file.h"

#include <cstdio>
#include <cstring>

#include "util/crc32.h"
#include "util/le_bytes.h"

namespace devices::hid {

namespace {

constexpr uint8_t kMagic[4]   = {'J', 'M', 'A', 'P'};
constexpr uint8_t kSetVersion = 1;

// Набор из одних байтов: на него указывают прямо во флеше, без копии.
constexpr uint8_t kXboxFile[] = {
#include "devices/hid/pad_preset_xbox.inc"
};
static_assert(alignof(PadSet) == 1, "the set is read in place");

// Сумма вшитого набора проверяется один раз.
enum class PresetCheck : uint8_t { Unknown, Good, Bad };
PresetCheck s_xbox_state = PresetCheck::Unknown;

// Заголовок с версией и данные длиной bytes; сумма - по данным.
bool file_ok(const uint8_t* in, uint32_t n, uint8_t version, uint32_t bytes) {
    if (n != kPadFileHeader + bytes || std::memcmp(in, kMagic, sizeof(kMagic)) != 0 || in[kPadFileVersionAt] != version) return false;
    return util::le32(in + kPadFileCrcAt) == util::crc32(in + kPadFileHeader, bytes);
}

} // namespace

bool pad_file_check(const uint8_t* in, uint32_t n) {
    return file_ok(in, n, kPadFileVersion, sizeof(PadOne));
}

void pad_file_build(const PadOne& o, PadKind kind, uint8_t* out) {
    std::memcpy(out, kMagic, sizeof(kMagic));
    out[kPadFileVersionAt]  = kPadFileVersion;
    out[kPadFileKindAt]     = static_cast<uint8_t>(kind);
    out[kPadFileKindAt + 1] = 0;
    out[kPadFileKindAt + 2] = 0;
    std::memcpy(out + kPadFileHeader, &o, sizeof(o));
    util::put_le32(out + kPadFileCrcAt, util::crc32(out + kPadFileHeader, sizeof(o)));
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
    if (s_xbox_state == PresetCheck::Unknown) {
        s_xbox_state = file_ok(kXboxFile, sizeof(kXboxFile), kSetVersion, sizeof(PadSet)) ? PresetCheck::Good : PresetCheck::Bad;
    }
    return s_xbox_state == PresetCheck::Good ? reinterpret_cast<const PadSet*>(kXboxFile + kPadFileHeader) : nullptr;
}

} // namespace devices::hid
