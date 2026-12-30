// SPDX-License-Identifier: MIT
#pragma once

// Числа протокола, общие для частей хоста Bluetooth (host, classic, le).

#include <cstdint>
#include <cstring>

namespace net::bt {

// Команды: группа << 10 | номер.
inline constexpr uint16_t kCreateConnection  = 0x0405;
inline constexpr uint16_t kDisconnect        = 0x0406;
inline constexpr uint16_t kCancelConnection  = 0x0408;
inline constexpr uint16_t kAcceptConnection  = 0x0409;
inline constexpr uint16_t kRejectConnection  = 0x040a;
inline constexpr uint16_t kLinkKeyReply      = 0x040b;
inline constexpr uint16_t kLinkKeyNone       = 0x040c;
inline constexpr uint16_t kPinReply          = 0x040d;
inline constexpr uint16_t kAuthenticate      = 0x0411;
inline constexpr uint16_t kEncrypt           = 0x0413;
inline constexpr uint16_t kIoCapabilityReply = 0x042b;
inline constexpr uint16_t kConfirmReply      = 0x042c;
inline constexpr uint16_t kPasskeyNone       = 0x042f;
inline constexpr uint16_t kReset             = 0x0c03;
inline constexpr uint16_t kWriteScanEnable   = 0x0c1a;
inline constexpr uint16_t kWriteLinkTimeout  = 0x0c37;
inline constexpr uint16_t kLeCreate          = 0x200d;
inline constexpr uint16_t kLeCreateCancel    = 0x200e;
inline constexpr uint16_t kLeListClear       = 0x2010;
inline constexpr uint16_t kLeListAdd         = 0x2011;
inline constexpr uint16_t kLeUpdate          = 0x2013;
inline constexpr uint16_t kLeEncrypt         = 0x2019;

inline constexpr uint8_t kReasonUser = 0x13; // отключил пользователь

// Каналы L2CAP с постоянными номерами.
inline constexpr uint16_t kCidSignal   = 1;
inline constexpr uint16_t kCidAtt      = 4;
inline constexpr uint16_t kCidLeSignal = 5;
inline constexpr uint16_t kCidSmp      = 6;

inline uint16_t get16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}
inline void put16(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
inline uint32_t get32(const uint8_t* p) {
    return get16(p) | static_cast<uint32_t>(get16(p + 2)) << 16;
}
// SDP - старшим байтом вперёд.
inline uint16_t get16be(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] << 8 | p[1]);
}
inline void put16be(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

} // namespace net::bt
