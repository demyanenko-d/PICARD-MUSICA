// SPDX-License-Identifier: MIT
#pragma once

// Настраиваемые компромиссы точности, памяти и процессора. Исключение -
// параметры ревербератора, кроме SOUNDSINTH_REVERB_WET_Q15: они константы
// ревербератора, подобраны по эталону вместе.
//
// Значения под #ifndef переопределяются через -D, как PICO_CONFIG в SDK.
// Размеры массивов и раскладка памяти (слоты, голоса, буферы вывода, пулы,
// таблицы PSRAM, стек рендера) - без #ifndef: -D только на одну цель дал бы
// разный sizeof в разных единицах трансляции без предупреждения. Сейчас -D
// на них даёт "redefined", и побеждает config.h.

// --- Память ---

// PSRAM под таблицы банка с карты (всё, кроме PCM): GeneralUser GS 598.7 КБ,
// Timbres of Heaven 599.7, SGM 486.5. Не влезли - играет банк из флеша.
// 640, а не 768: при 768 сэмплам не хватает 24 КБ на The HYBRID Collage.
#define SOUNDSINTH_BANK_SD_TABLE_BYTES (640u * 1024u)

// --- Голоса ---

// Слоты 0..channel_count-1 - каналы, за ними фоновые голоса NNA. Звучит не
// больше SOUNDSINTH_MAX_VOICES, каналы первыми. 32 слота - около 10 КБ
// статики; голос - 257 нс на плате, 64 голоса - загрузка 70-76%.
#define SOUNDSINTH_MAX_CHANNELS 64u // каналов паттерна
#define SOUNDSINTH_MAX_VOICES   80u // физических голосов одновременно

// Слотов под фоновые голоса NNA (IT и .mid); звучат в пределах
// SOUNDSINTH_MAX_VOICES.
#define SOUNDSINTH_MAX_NNA_VOICES 32u
// Записей состояния: каналы и за ними фоновые голоса NNA (96).
#define SOUNDSINTH_MAX_SLOTS (SOUNDSINTH_MAX_CHANNELS + SOUNDSINTH_MAX_NNA_VOICES)

// Антиклик: за сколько выходных отсчётов громкость голоса доходит до
// нового значения; без него ступенька на границе тика щёлкает на каждой
// строке. 44 - 1 мс при 44100 (.mid задаёт своё); 0 выключает.
#ifndef SOUNDSINTH_VOLUME_RAMP_SAMPLES
#define SOUNDSINTH_VOLUME_RAMP_SAMPLES 44u
#endif

// Виды интерполяции, которые есть только в рендере на ПК. Проход голоса на
// плате лежит в SRAM копией на каждый кодек и вид, и копия без пользы - это
// 1.2..1.3 КБ. Эрмитову не включает ни один загрузчик, лесенка - ключ
// pc_player.
#ifndef SOUNDSINTH_INTERP_HOLD
#if PICO_ON_DEVICE
#define SOUNDSINTH_INTERP_HOLD 0
#else
#define SOUNDSINTH_INTERP_HOLD 1
#endif
#endif
#ifndef SOUNDSINTH_INTERP_HERMITE
#if PICO_ON_DEVICE
#define SOUNDSINTH_INTERP_HERMITE 0
#else
#define SOUNDSINTH_INTERP_HERMITE 1
#endif
#endif

// --- Сброс голосов при перегрузке ---

// Пороги с гистерезисом, в процентах загрузки рендера. Верхний: при 95 IT с
// частыми нотами NNA (filt_ace-light.it) срывал буфер 20 раз за трек -
// сглаженная загрузка отстаёт от всплеска на строке; при 90 срывов 0.
// Нижний: при 85 бюджет всё время растёт к потолку и снова режет.
#ifndef SOUNDSINTH_VOICE_CULL_HIGH_PCT
#define SOUNDSINTH_VOICE_CULL_HIGH_PCT 92u
#endif
#ifndef SOUNDSINTH_VOICE_CULL_LOW_PCT
#define SOUNDSINTH_VOICE_CULL_LOW_PCT 75u
#endif
// Нижняя граница бюджета - защита от ошибочного замера, который загасил
// бы музыку целиком.
#ifndef SOUNDSINTH_VOICE_CULL_MIN_VOICES
#define SOUNDSINTH_VOICE_CULL_MIN_VOICES 8u
#endif

// Голос живого канала считается "тихим" (и потому расходным), если он
// тише этой доли самого громкого живого голоса. Мелодия и бас держатся у
// максимума, подкладки и эхо - заметно ниже.
#ifndef SOUNDSINTH_VOICE_CULL_QUIET_NUM
#define SOUNDSINTH_VOICE_CULL_QUIET_NUM 1u
#endif
#ifndef SOUNDSINTH_VOICE_CULL_QUIET_DEN
#define SOUNDSINTH_VOICE_CULL_QUIET_DEN 4u
#endif
// Подъём на голос за столько тиков (32 - 0.64 с). При быстром подъёме
// бюджет мечется и каналы мерцают - на слух хуже ровно уменьшенной полифонии.
#ifndef SOUNDSINTH_VOICE_CULL_RISE_TICKS
#define SOUNDSINTH_VOICE_CULL_RISE_TICKS 32u
#endif

// Спуск: голос на столько процентов загрузки сверх верхнего порога. Голос с
// фильтром - около 2% загрузки (528 нс у Raw8 при отсчёте 22.7 мкс), отсюда 2.
// Потолок шага - чтобы всплеск замера не срезал полифонию целиком.
#ifndef SOUNDSINTH_VOICE_CULL_STEP_PCT
#define SOUNDSINTH_VOICE_CULL_STEP_PCT 2u
#endif
#ifndef SOUNDSINTH_VOICE_CULL_MAX_STEP
#define SOUNDSINTH_VOICE_CULL_MAX_STEP 8u
#endif

// Фильтры каналов MIDI (CC74) под перегрузкой: ниже этого среза (2.1 кГц,
// деления .mid) не снимаются; возврат - на столько делений (четверть октавы)
// за SOUNDSINTH_VOICE_CULL_RISE_TICKS тиков низкой нагрузки.
#ifndef SOUNDSINTH_FILTER_SHED_FLOOR
#define SOUNDSINTH_FILTER_SHED_FLOOR 64u
#endif
#ifndef SOUNDSINTH_FILTER_RISE_STEP
#define SOUNDSINTH_FILTER_RISE_STEP 4u
#endif

// Цена голоса в наносекундах, замерено на RP2350 при 300 МГц. BASE - всё,
// кроме распаковки; DECODE - один вызов декодера Dpcm8 (84 такта); FILTER -
// резонансный фильтр.
//
// Жертва при перегрузке выбирается по цене, а не только по громкости: Raw8
// без фильтра стоит 372 нс, Dpcm8 на шаге 3 с фильтром - 1090, почти втрое
// больше, а самый тихий голос обычно самый дешёвый.
//
// У Dpcm8 распаковка последовательная: step вызовов на выходной отсчёт,
// цена растёт с высотой. Raw8 и Raw16 прыгают за постоянное время.
#ifndef SOUNDSINTH_VOICE_COST_BASE_NS
#define SOUNDSINTH_VOICE_COST_BASE_NS 91u
#endif
// За один вызов, у Dpcm8 умножается на step.
#ifndef SOUNDSINTH_VOICE_COST_DECODE_NS
#define SOUNDSINTH_VOICE_COST_DECODE_NS 281u
#endif
#ifndef SOUNDSINTH_VOICE_COST_FILTER_NS
#define SOUNDSINTH_VOICE_COST_FILTER_NS 156u
#endif

// --- Вывод звука: пул буферов ---
#define SOUNDSINTH_AUDIO_BUFFER_FRAMES 256u // размер одного буфера, стерео-фреймов

// --- Только .mid ---

// На сколько выше основного тона держать срез фильтра у .mid, в единицах
// шкалы IT (24 на октаву). 0 - ровно основной тон, мало: остаётся синус без
// второй гармоники.
#ifndef SOUNDSINTH_MIDI_FILTER_NOTE_MARGIN
#define SOUNDSINTH_MIDI_FILTER_NOTE_MARGIN 24
#endif

// Лимитер и компрессор. Включает формат флагом Song::limiter_enabled;
// сейчас ни один: .mid играет как эталон, перегруз мягко насыщается,
// трекерный уровень задан файлом.

// Потолок лимитера в отсчётах. Ровно шкала: лимитер срабатывает только
// там, где иначе была бы полка. Без компрессора неклипующий рендер
// совпадает побайтово с рендером без лимитера - проверяет тест.
#ifndef SOUNDSINTH_MIDI_LIMITER_CEILING
#define SOUNDSINTH_MIDI_LIMITER_CEILING 32767
#endif

// Восстановление усиления: за кадр добирается 1/2^N недостающего. 11 при
// 44.1 кГц - постоянная времени около 46 мс. Быстрее - искажение на басу,
// медленнее - проседание после удара.
#ifndef SOUNDSINTH_MIDI_LIMITER_RELEASE_SHIFT
#define SOUNDSINTH_MIDI_LIMITER_RELEASE_SHIFT 11
#endif

// Компрессор - ступень лимитера перед потолком, без лимитера не работает.
// Порог 90% и наклон 16:1: крутой наклон при высоком пороге трогает только
// макушки. Опущенный потолок лимитера полку не убирает, а переносит ниже.
#ifndef SOUNDSINTH_MIDI_COMPRESSOR_THRESHOLD
#define SOUNDSINTH_MIDI_COMPRESSOR_THRESHOLD 29491
#endif
// Доля ужатия в Q15. Наклон: выход/порог = a + (1-a)*вход/порог, то есть
// степень сжатия равна 1/(1-a). 30720/32768 = 0.9375 - это 16:1.
#ifndef SOUNDSINTH_MIDI_COMPRESSOR_AMOUNT
#define SOUNDSINTH_MIDI_COMPRESSOR_AMOUNT 30720
#endif

// --- Ревербератор ---

// Возврат общего ревербератора, Q15, множитель поверх посыла CC91. На 9 дБ
// выше эталона: на его уровне возврат на 21 дБ ниже сухого и не слышен, при
// +12 дБ чаще насыщение суммы. Подобран вместе с kInputShift и kOutputShift.
#ifndef SOUNDSINTH_REVERB_WET_Q15
#define SOUNDSINTH_REVERB_WET_Q15 21522
#endif

// --- Хорус ---

// Громкость возврата общего хоруса, Q15. Посыл задаёт канал через CC93,
// это множитель поверх него. 0.5 - уровень хоруса GS по умолчанию (64 из
// 127).
#ifndef SOUNDSINTH_CHORUS_WET_Q15
#define SOUNDSINTH_CHORUS_WET_Q15 16384
#endif

// --- Живой MIDI ---

// Упреждение события: столько миллисекунд оно ждёт в очереди, прежде чем
// прозвучать. За это время строится инструмент и подгружается PCM его
// сэмплов из флеша (типичный сэмпл банка - 2 мс, самый большой - 13).
// Задержка живого режима = упреждение плюс тик.
#ifndef SOUNDSINTH_LIVE_MIDI_LOOKAHEAD_MS
#define SOUNDSINTH_LIVE_MIDI_LOOKAHEAD_MS 100u
#endif

// Темп живой песни: строка = тик, 250 даёт ровно 10 мс на тик.
#ifndef SOUNDSINTH_LIVE_MIDI_TEMPO
#define SOUNDSINTH_LIVE_MIDI_TEMPO 250u
#endif

// Затухание перед концом трека из файла: последние секунды громкость сходит
// к нулю, трек не обрывается на полном звуке. У короткого трека - не больше
// четверти его длины. Журнал VGM с петлёй эти секунды играет дальше; песня
// не продлевается - за её концом идёт её же начало.
#ifndef SOUNDSINTH_END_FADE_SECONDS
#define SOUNDSINTH_END_FADE_SECONDS 4u
#endif

// --- Прогон на ПК ---

// Счётчики прогона (упаковщик паттернов, хранилище PSRAM) для отчётов ПК:
// 1 ставит сборка ПК (ports/pc/CMakeLists.txt), на плате их нет.
#ifndef SOUNDSINTH_TEST_COUNTERS
#define SOUNDSINTH_TEST_COUNTERS 0
#endif
