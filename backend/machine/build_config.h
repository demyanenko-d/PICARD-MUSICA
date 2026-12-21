// SPDX-License-Identifier: MIT
#pragma once

// Ключи сборки хоста: переопределяются -D.

// Бипер машины, порт #FE: 0 - не играть, 1 - разряд 4 (EAR), 2 - разряд 4
// и разряд 3 (MIC) в 10 раз тише, как на выходе ULA 48K.
#ifndef SOUNDSINTH_BEEPER
#define SOUNDSINTH_BEEPER 2u
#endif
static_assert(SOUNDSINTH_BEEPER <= 2u, "SOUNDSINTH_BEEPER: 0 off, 1 EAR, 2 EAR and MIC");

// Кнопка между GPIO37 и землёй: 1 - нажатая в работе подаёт NMI машине.
// Зажатая при включении она открывает конфигуратор при любом значении.
#ifndef SOUNDSINTH_NMI_BUTTON
#define SOUNDSINTH_NMI_BUTTON 1
#endif
