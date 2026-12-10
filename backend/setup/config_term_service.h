// SPDX-License-Identifier: MIT
#pragma once

// Конфигуратор-терминал на плате: меню рисует экран в страницу, ПЗУ его
// выводит и присылает нажатия. Цикл Core1.

#include <cstdint>

#include "player/config/config_page.h"
#include "setup/config_ui.h"

namespace setup {

// Память меню: три копии настроек и сетка кадра. Начало арены, взятое
// при входе в конфигуратор.
uint32_t config_term_mem_bytes();

// Память меню при входе в конфигуратор; nullptr - меню нет, ПЗУ сообщит,
// что плата не отвечает.
void config_term_reserve(void* mem);

// Страница - терминал, меню - с начала, если память дали. Зовётся до
// выхода машины из сброса.
bool config_term_begin(uint8_t* page);
bool config_term_on();

// Нажатия, захват клавиши, кадр. Возвращает выход, который выбрали.
ConfigUiExit config_term_serve(uint8_t* page);
const player::config::Settings& config_term_draft();

} // namespace setup
