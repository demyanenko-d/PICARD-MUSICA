// SPDX-License-Identifier: MIT
#pragma once

// Замер порта с ПК (backend/ports/pc/tools/bridge_tool.cpp): Net0 возвращает
// принятое, Net1 считает и выбрасывает, Net2 шлёт столько байт, сколько
// попросили (Ask::Source).

#include <cstdint>

#include "net/bridge/mux.h"

namespace esp32bridge {

class Bench {
public:
    void attach(net::bridge::Mux& mux);
    void reset(); // сеанс начат заново
    void source(uint32_t bytes) { source_left_ = bytes; }

private:
    static constexpr uint32_t kEcho = 2048;

    uint32_t source_left_ = 0, source_at_ = 0;
    uint32_t in_ = 0, out_ = 0;
    uint8_t echo_[kEcho];
};

} // namespace esp32bridge
