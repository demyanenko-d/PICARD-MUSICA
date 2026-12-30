// SPDX-License-Identifier: MIT
#pragma once

// Кадр моста ESP32-C3 в потоке байт USB CDC:
//
//   COBS( канал:1 | номер:1 | данные:0..512 | CRC16:2 ) 00
//
// Нуль бывает только на границе кадра: после чужого текста (загрузчик ПЗУ
// модуля пишет в тот же порт) или перезапуска приёмник встаёт на следующем
// нуле. Протокол целиком - project_docs/esp_bridge_plan.md, раздел 2.

#include <cstdint>

namespace net::bridge {

inline constexpr uint32_t kFrameData = 512;
inline constexpr uint32_t kFrameRaw  = 2 + kFrameData + 2;
// COBS добавляет байт на каждые 254 и один в начале, за кадром - нуль.
inline constexpr uint32_t kFrameWire = kFrameRaw + kFrameRaw / 254u + 1u + 1u;

// CRC-16/CCITT-FALSE.
uint16_t crc16(const uint8_t* p, uint32_t n);

// Кадр в out (kFrameWire байт); raw - канал, номер и n байт данных, за ними
// место под сумму. Возвращает длину в потоке.
uint32_t encode_frame(uint8_t* raw, uint32_t n, uint8_t* out);

struct Frame {
    uint8_t channel;
    uint8_t number;
    const uint8_t* data; // до следующего вызова feed
    uint32_t bytes;
};

class FrameReader {
public:
    // Берёт байты потока до конца кадра или куска; used - сколько взято.
    // true - кадр цел и лежит в out.
    bool feed(const uint8_t* p, uint32_t n, uint32_t& used, Frame& out);
    // Кадры, выброшенные по длине, сумме или разметке, и чужой текст.
    uint32_t damaged() const { return damaged_; }

private:
    bool finish(Frame& out);

    uint32_t at_      = 0;
    uint32_t damaged_ = 0;
    uint8_t left_     = 0;     // байт до следующего кода COBS
    bool zero_        = false; // за группой следует нуль
    bool lost_        = false; // до нуля - выбросить
    uint8_t raw_[kFrameRaw];
};

} // namespace net::bridge
