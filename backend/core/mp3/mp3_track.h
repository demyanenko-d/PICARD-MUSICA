// SPDX-License-Identifier: MIT
#pragma once

// Трек MP3 в памяти трека: кольцо файла - в данных трека PSRAM, поток,
// буферы декодера и теги - в арене. Живёт до смены трека.

#include <cstdint>

#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"
#include "core/audio/stream_track.h"
#include "core/mp3/mp3.h"

namespace soundsinth::mp3 {

// Кольцо перед стартом звука: 1.6 с при 320 кбит/с, 4 с при 128.
inline constexpr uint32_t kPrefillBytes = 64u * 1024u;
// Кусок пополнения - окно шины.
inline constexpr uint32_t kFeedBytes = 4096;
// Выше kPaceBytes в кольце кусок идёт не чаще раза в feed_us - 1.25 среднего
// битрейта. Хост отдаёт файл около 100 КБ/с: без предела пополнение кольца
// занимает его целиком.
inline constexpr uint32_t kPaceBytes = 256u * 1024u;

// Теги ID3 в CP866, по местам метаданных 0x10-0x14: название, исполнитель,
// альбом, (система - пусто), год. Пустая строка - тега нет.
inline constexpr uint32_t kTags     = 5;
inline constexpr uint32_t kTagBytes = 64;

struct Track {
    Stream stream;
    soundsinth::audio::StreamTrack iface;
    Header first;              // первый кадр
    uint32_t total_frames = 0; // длина в кадрах выхода: Xing, VBRI или по битрейту
    uint32_t kbps         = 0; // средний битрейт: байт звука на длину, у VBR тоже
    uint32_t audio_start  = 0; // за тегом ID3v2
    uint32_t feed_us      = 0; // шаг пополнения выше kPaceBytes, 0 - без предела
    uint32_t next_feed_us = 0;
    char tags[kTags][kTagBytes]{};
};

// Сбрасывает mem, кладёт в неё трек и наполняет кольцо на kPrefillBytes.
// nullptr - отказ, причина в error.
Track* load_track(soundsinth::io::ByteSource src, soundsinth::memory::TrackMemory& mem, const char** error);

// Один кусок файла в кольцо. true - кусок положен; false - кольцо полно,
// файл весь в нём или источник не отдал байт.
bool feed(Track& t, soundsinth::io::ByteSource src);
// feed с пределом скорости выше kPaceBytes; false и когда кусок ещё рано.
bool feed_paced(Track& t, soundsinth::io::ByteSource src, uint32_t now_us);

} // namespace soundsinth::mp3
