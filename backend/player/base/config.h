// SPDX-License-Identifier: MIT
#pragma once

// Ключи сеанса и звуковой цепочки: буферы вывода, задачи, подкачка .mid.
//
// Отдельно от core/config.h: ядро не читает ни одного из них. Значения
// под #ifndef переопределяются через -D.

#include <cstdint>

#include "core/config.h" // SOUNDSINTH_AUDIO_BUFFER_FRAMES - длина буфера пула

// --- Задачи ---

// Стеки задач рендера, тика и живых источников - platform::kOsTaskStackWords.
// 1 - тик движка прямо в рендере, задача тика не будится. Только для
// замера цены задачи: звук тот же побайтно, рендер считает и тик.
#ifndef SOUNDSINTH_TICK_IN_RENDER
#define SOUNDSINTH_TICK_IN_RENDER 0
#endif

// Приоритет задач рендера и тика; задача живых источников у вывода - на
// единицу выше.
#ifndef SOUNDSINTH_RENDER_TASK_PRIORITY
#define SOUNDSINTH_RENDER_TASK_PRIORITY 2u
#endif

// --- Пул буферов вывода ---

// Буферов в пуле ровно столько, сколько их бывает вне очереди свободных:
// два у вывода (играет и заряжен), очередь готовых и тот, что пишет
// рендер, - формула в static_assert ниже. Лишний в обороте не участвует
// никогда. Задержка звука - весь пул без играющего (5 - около 23 мс).
// Длина буфера - у ядра: по ней считает и микшер.
//
// Появится второй потребитель, держащий больше одного буфера, - поднять и
// его: иначе рендер встанет в begin_write.
#ifndef SOUNDSINTH_AUDIO_BUFFER_COUNT
#define SOUNDSINTH_AUDIO_BUFFER_COUNT 5u
#endif
// Сколько отрендеренных буферов можно накопить впрок. Это и есть запас на
// всплеск: end_write ждёт места в очереди готовых, поэтому рендер опережает
// вывод ровно на её глубину, сколько бы буферов ни было в пуле.
// Живой MIDI: отрисовка буфера доходит до 7.8 мс при длине буфера 5.8 -
// всплеск тика не укладывается, и при глубине 1 это провал вывода.
#ifndef SOUNDSINTH_RENDERED_QUEUE_DEPTH
#define SOUNDSINTH_RENDERED_QUEUE_DEPTH 2u
#endif
static_assert(SOUNDSINTH_AUDIO_BUFFER_COUNT >= SOUNDSINTH_RENDERED_QUEUE_DEPTH + 3u, "pool: two at the output, the ready queue and the render buffer");

// --- .mid ---

// Банк на карте: путь в корне без префикса тома - том по умолчанию карта
// (kVolumeCard). Формат 8.3, чтобы файл был виден и без поддержки длинных
// имён.
#ifndef SOUNDSINTH_BANK_SD_PATH
#define SOUNDSINTH_BANK_SD_PATH "/midi.ssb"
#endif

// Сколько секунд звука у .mid загружать до старта. Звук стартует раньше,
// чем приехали все сэмплы, остальное грузится фоном; нота, чей сэмпл ещё не
// загружен, не звучит. Граница "первые два паттерна" у .mid бывает короче
// секунды - длину паттерна задают сетка и темп, - поэтому мера во времени.
// 0 - два паттерна.
//
// Цена - задержка перед первой нотой, заметная с банком на карте.
#ifndef SOUNDSINTH_MIDI_PREFETCH_SECONDS
#define SOUNDSINTH_MIDI_PREFETCH_SECONDS 10
#endif

// Тишина, после которой живой режим выключается: либо пауза между пьесами,
// либо со Спектрума запустили другое приложение.
#ifndef SOUNDSINTH_LIVE_MIDI_TIMEOUT_MS
#define SOUNDSINTH_LIVE_MIDI_TIMEOUT_MS 5000u
#endif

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

// Звук: опустошения буфера и тайминг движка.
//   0 - выключено.
//   1 - строка сразу при росте счётчика опустошений; bg - сколько из них
//       пришлось на фоновую догрузку сэмпла. Все под догрузкой -
//       конкуренция ядер за память, а не битые данные.
//   2 - плюс строка раз в 3 с * SOUNDSINTH_LOG_RARITY (24 с при 8):
//       активные голоса, пик, самый дорогой тик, нс на голос и отсчёт,
//       статистика декодера.
#ifndef SOUNDSINTH_AUDIO_DIAG
#define SOUNDSINTH_AUDIO_DIAG 2
#endif
