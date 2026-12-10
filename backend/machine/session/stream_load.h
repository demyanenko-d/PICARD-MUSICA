// SPDX-License-Identifier: MIT
// Треки без песни движка: журнал VGM, MP3 и модуль трекера чипа. Вид файла
// по первым байтам и загрузка в поток плеера.
#pragma once

#include <cstdint>

#include "core/audio/stream_track.h"

namespace machine {

struct SessionOrchestrator;

// Что за файл у сеанса: песня для загрузчиков движка или поток.
enum class FileKind : uint8_t { Song, Vgm, Mp3, Chiptune };
FileKind session_file_kind(SessionOrchestrator& orch);

// Форматы - по сборке (SOUNDSINTH_WITH_VGM, _CHIPTUNE, _MP3): выключенный
// не узнаётся, файл уходит загрузчикам песен.

// Загрузка в поток вида kind (не Song); nullptr - отказ, причина в
// orch.track.load_result.
soundsinth::audio::StreamTrack* load_stream(SessionOrchestrator& orch, FileKind kind);
// Модуль чипа внутри файла после отказа загрузчиков песен (песня с
// проигрывателем Z80). nullptr - не нашёлся, файл велик или чиптюна в
// сборке нет; причины отказа песен остаются.
soundsinth::audio::StreamTrack* load_embedded_chiptune(SessionOrchestrator& orch);
// Шаг потока: дочитать журнал VGM или подкачать кольцо MP3. true - что-то сделано.
bool stream_feed(SessionOrchestrator& orch);
// Полоса загрузки хосту: у VGM - прочитано из файла, КБ; у MP3 - заполнение кольца.
void publish_stream_buffer(SessionOrchestrator& orch);

} // namespace machine
