// SPDX-License-Identifier: MIT
#pragma once

// Метаданные трека для хоста (код 0x1B): строки формата, чипов и тегов,
// блоками по 16 байт, блок - кадр. Кадр собирается при выставлении.

#include <atomic>
#include <cstdint>

#include "machine/protocol/host_protocol.h"

namespace soundsinth::vgm {
class Player;
}
namespace soundsinth::mp3 {
struct Track;
}
namespace soundsinth::chiptune {
struct Track;
}
namespace player::load {
enum class TrackFormat : uint8_t;
}
namespace soundsinth::model {
struct Song;
}

namespace machine::protocol {

// Тип метаданных - байт 0 кадра (без бита последнего кадра).
inline constexpr uint8_t kMetaFormat   = 0x01; // метка 4, класс 1, версия BCD 2
inline constexpr uint8_t kMetaParams   = 0x02; // числа формата, BCD u32 каждое
inline constexpr uint8_t kMetaTagFirst = 0x10; // 0x10-0x16 - теги
inline constexpr uint8_t kMetaProgram  = 0x17; // чем сделан трекерный файл; у .mid - стандарт и что играет
inline constexpr uint8_t kMetaFound    = 0x18; // где модуль чипа в файле и чем упакован
inline constexpr uint8_t kMetaChipLine = 0x19; // чипы с частотами и частота кадров, текстом
inline constexpr uint8_t kMetaChip     = 0x20; // 0x20-0x2F - чип 0..15

// Класс формата - байт 4 строки формата.
inline constexpr uint8_t kClassTracker = 1;
inline constexpr uint8_t kClassMidi    = 2;
inline constexpr uint8_t kClassChip    = 3;
inline constexpr uint8_t kClassAudio   = 4; // сжатый звук: MP3

// Тегов готовым текстом: места 0x10-0x14.
inline constexpr uint32_t kTextTags = 5;

struct TrackMeta {
    char format[4]   = {}; // метка ASCII, хвост нулями
    uint8_t klass    = 0;
    uint16_t version = 0; // цифрами BCD, как в файле
    // Чипы и теги журнала; nullptr - трек играет движок, чип "MUSICA".
    const soundsinth::vgm::Player* vgm = nullptr;
    // Трек движка: числа формата, название, программа; nullptr - их нет.
    const soundsinth::model::Song* song = nullptr;
    // Теги готовым текстом CP866 с нулём в конце, места 0x10-0x14; nullptr
    // или пустая строка - тега нет. Чипа у такого трека нет.
    const char* text[kTextTags] = {};
    // Числа сжатого звука: средний битрейт, кбит/с, частота, Гц, каналов.
    uint32_t audio[3] = {};
    // Где модуль чипа в файле, ASCII с нулём; пусто - модуль и есть файл.
    // У .mid - строка 0x13: имя банка и откуда он.
    char found[40] = {};
    // hidden_chips: разряд i - чип i журнала заведён заранее и ещё не звучал.
    // shown_tricks: выставленные приёмы chiptune::kTrick*; tricks - их источник, nullptr - нет.
    uint32_t hidden_chips               = 0;
    uint32_t shown_tricks               = 0;
    const std::atomic<uint32_t>* tricks = nullptr;
    uint32_t origin_hz                  = 0; // у отметки RECALC - частота источника
    uint32_t frame_centi_hz             = 0; // частота кадров машины, сотые Гц; 0 - из журнала
    // Строка 0x19: чипы, частоты и частота кадров для показа, ASCII с нулём.
    // У .mid - строка 0x17: "MIDI SSB XG REVERB", SSB - банк с карты.
    char chip_line[64] = {};
};

// Поставщик для HostProtocol::set_track_meta, user - TrackMeta.
bool track_meta_frame(void* user, uint8_t frame, uint8_t (&out)[HostProtocol::kTrackMetaBytes]);

// Метаданные трека - хосту: строка формата, класс, версия, теги. Источник
// один: song - трек движка, track - журнал VGM (у модуля чипа - его журнал
// и chip_track), mp3_track - сжатый звук; остальные nullptr.
void publish_track_meta(HostProtocol& host, player::load::TrackFormat format, const soundsinth::model::Song* song,
                        const soundsinth::vgm::Player* track = nullptr, const soundsinth::mp3::Track* mp3_track = nullptr,
                        const soundsinth::chiptune::Track* chip_track = nullptr);

// Длительность (выходные отсчёты) и счётчики трека - хосту, file_info.
// Звать после успешной загрузки, до готовности сеанса: хост показывает их
// сразу после разбора, до первого звука.
void publish_file_info(uint32_t total_frames, const soundsinth::model::Song& song);

// Чипы и приёмы, найденные по ходу игры (заведённый заранее бипер, DMA STE, SID): если
// их стало больше, метаданные трека уходят хосту заново. Звать раз в секунду.
void refresh_track_meta(HostProtocol& host);

} // namespace machine::protocol
