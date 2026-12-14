// SPDX-License-Identifier: MIT
// Сборка без MIDI (SOUNDSINTH_WITH_MIDI=0): банк инструментов не нужен.

#include "platform/log.h"

#include "player/bank/banks.h"

namespace player::bank {

void banks_open(const uint8_t*, uint32_t) {
    debug_log("boot: no MIDI in this build, instrument banks are not opened\n");
}

void banks_set_service(util::ServiceFn, void*) {}

} // namespace player::bank
