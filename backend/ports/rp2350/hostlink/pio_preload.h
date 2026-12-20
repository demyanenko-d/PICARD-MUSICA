// SPDX-License-Identifier: MIT
#pragma once

// Общее для блоков % c-sdk файлов .pio шины.

#include "hardware/pio.h"

// Загрузить X или Y автомата до запуска: слово в TX, pull, mov reg, osr.
static inline void sm_preload(PIO pio, uint sm, enum pio_src_dest reg, uint32_t v) {
    pio_sm_put_blocking(pio, sm, v);
    pio_sm_exec_wait_blocking(pio, sm, pio_encode_pull(false, false));
    pio_sm_exec_wait_blocking(pio, sm, pio_encode_mov(reg, pio_osr));
}
