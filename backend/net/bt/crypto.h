// SPDX-License-Identifier: MIT
#pragma once

// Шифр сопряжения LE (Bluetooth Core, том 3, часть H, 2.2): AES-128 и на нём
// подтверждение c1 и ключ s1. Все числа - младшим байтом вперёд, как в пакетах.

#include <cstdint>

namespace net::bt {

// FIPS-197, старшим байтом вперёд.
void aes128(const uint8_t (&key)[16], const uint8_t (&in)[16], uint8_t (&out)[16]);

struct PairingAddresses {
    uint8_t initiator[6];
    uint8_t responder[6];
    uint8_t initiator_type;
    uint8_t responder_type;
};

// req и rsp - запрос и ответ сопряжения вместе с байтом кода.
void pairing_confirm(const uint8_t (&tk)[16], const uint8_t (&random)[16], const uint8_t (&req)[7], const uint8_t (&rsp)[7], const PairingAddresses& a,
                     uint8_t (&out)[16]);
void pairing_key(const uint8_t (&tk)[16], const uint8_t (&responder_random)[16], const uint8_t (&initiator_random)[16], uint8_t (&out)[16]);

} // namespace net::bt
