// SPDX-License-Identifier: MIT
// Залитые программы: проигрыватель MIDI, резидент Z-Player, узнанные пробы.
#include <cstring>

#include "util/crc32.h"

#include "devices/gs/gs_commands.h"

namespace devices::gs {

// Килобайт паттерна по номеру позиции: номер паттерна - из таблицы порядка
// MOD, как у прошивки карты.
//
// Модуля нет или позиция за его пределами - отдаются нули: плеер покажет
// пустой паттерн, но не встанет.
void GsDevice::arm_pattern(uint8_t position) {
    ex_.block_left = 0;
    ex_.block_ptr  = nullptr;
    ++pattern_asks_;
    last_pattern_pos_       = position;
    last_pattern_num_       = 0xffu; // не нашлось - видно в журнале
    const uint32_t order_at = static_cast<uint32_t>(kModOrderTable) + position;
    if (resident_.module_image != nullptr && position < kModOrderCount && resident_.module_len > order_at) {
        const uint8_t pattern = resident_.module_image[order_at];
        last_pattern_num_     = pattern;
        const uint32_t at     = kModPatternsAt + static_cast<uint32_t>(pattern) * kPatternBytes;
        if (at + kPatternBytes <= resident_.module_len) {
            ++pattern_served_;
            serve_block(resident_.module_image + at, kPatternBytes);
            return;
        }
    }
    serve_block(nullptr, kPatternBytes);
}

// Залитое - проигрыватель MIDI? Сумма считается в обход семи мест, которые
// плеер правит под файл.
bool GsDevice::blob_is_midi() const {
    return blob_.len == kMidiBlobLen && blob_.crc == kMidiBlobCrc;
}

// Байт заливаемой программы (#1A). Сам он не нужен, но по трём подряд видно,
// зовёт ли программа приёмник потока из ПЗУ карты: `call #0C09` это CD 09 0C.
// Байты, которые плеер подставляет под файл, разбираются и входят в сумму
// нулём; смещения возрастают, так что хватает указателя на ближайшее.
void GsDevice::blob_take_byte(uint8_t value) {
    blob_.window = ((blob_.window << 8) | value) & 0xffffffu;
    if (blob_.window == kBlobLoaderCall) blob_.is_loader = true;
    uint8_t counted = value;
    if (blob_.skip_at < kMidiPatchCount && blob_.len == kMidiPatchOffsets[blob_.skip_at]) {
        switch (blob_.skip_at) {
            case kPatchDivisionLo:
                blob_.facts.division = static_cast<uint16_t>((blob_.facts.division & 0xff00u) | value);
                break;
            case kPatchDivisionHi:
                blob_.facts.division = static_cast<uint16_t>((blob_.facts.division & 0x00ffu) | (value << 8));
                break;
            case kPatchUnknown: // что это, не выяснено; плеер кладёт #FF
                break;
            case kPatchFirstTrack:
                blob_.facts.first_track = value;
                break;
            case kPatchTrackCount:
                blob_.facts.track_count = value;
                break;
            case kPatchLengthLo:
                blob_.facts.file_length = static_cast<uint16_t>((blob_.facts.file_length & 0xff00u) | value);
                break;
            default: // kPatchLengthHi
                blob_.facts.file_length = static_cast<uint16_t>((blob_.facts.file_length & 0x00ffu) | (value << 8));
                break;
        }
        ++blob_.skip_at;
        counted = 0;
    }
    blob_.crc = util::crc32_update(blob_.crc, &counted, 1);
    ++blob_.len;
}

// Ответ #01: флаги дорожек выше окна, строки окна с first, флаги ниже.
void GsDevice::build_midi_state(uint8_t first) {
    uint8_t above = 0;
    uint8_t below = 0;
    for (uint8_t i = 0; i < midi_.track_count; ++i) {
        const uint8_t flag = midi_.tracks != nullptr ? midi_.tracks[i] : 0u;
        if (i < first) {
            above |= flag;
        } else if (i >= static_cast<uint8_t>(first + kMidiStateRows)) {
            below |= flag;
        }
    }
    midi_state_[kStateAbove] = above;
    for (uint8_t r = 0; r < kMidiStateRows; ++r) {
        const uint8_t track         = static_cast<uint8_t>(first + r);
        midi_state_[kStateRows + r] = (midi_.tracks != nullptr && track < midi_.track_count) ? midi_.tracks[track] : 0u;
    }
    midi_state_[kStateBelow] = below;
}

// Команды залитого проигрывателя MIDI; ответы - из разбора плеера. false -
// код чужой: блоб завершается, команду обслуживает прошивка.
bool GsDevice::midi_command(uint8_t value, Event* event_out) {
    if (midi_.await_state_arg) {
        // Аргумент #01: первая дорожка видимого окна.
        midi_.await_state_arg = false;
        build_midi_state(value);
        serve_block(midi_state_, kMidiStateBytes);
        return true;
    }
    switch (value) {
        case kMidiCmdFrame:
            if (const uint16_t len = midi_.frame_len; len != 0 && midi_.frame != nullptr) {
                ex_.block_ptr  = midi_.frame;
                ex_.block_left = len;
                // Отданную порцию забываем: не успей основной поток
                // приготовить следующую, плеер получил бы ту же самую
                // второй раз, то есть те же ноты дважды. Пустая порция -
                // это пропущенный кадр, слышно её не будет.
                midi_.frame_len = 0;
            } else {
                // Играть нечего: пустая порция - это один #FF.
                respond_u8(kMidiFrameEnd);
                ++midi_frames_empty_;
            }
            ++midi_frames_served_;
            midi_.frame_wanted = true;
            set_status_from_exchange();
            *event_out = Event::MidiFrame;
            return true;
        case kMidiCmdState: // следующий код - аргумент
            midi_.await_state_arg = true;
            return true;
        case kMidiCmdReady: // ноль - файл разобран, таблицы готовы
            respond_u8(midi_.ready ? 0u : kMidiNotReady);
            return true;
        case kMidiCmdNames:
            serve_block(midi_names_, kMidiNamesBytes);
            return true;
        case kMidiCmdInfo:
            serve_block(midi_info_, kMidiInfoBytes);
            return true;
        default:
            return false;
    }
}

// Выбрать подмену по тому, что залили. Ответ не отдаётся сразу: программа
// отвечает на следующую команду плеера.
void GsDevice::arm_blob_answer() {
    blob_.answer_len = 0;
    // Проигрыватель MIDI опознан и запущен ещё на коде команды, поток за
    // ним открывается там же; подмены ему нет.
    if (blob_is_midi()) return;
    // Резидент на следующую команду не отвечает, а обслуживает свои
    // команды. Тел три - у ранних версий плеера свои, у поздних общее.
    for (const ResidentBlob& r : kResidentBlobs) {
        if (r.crc == blob_.crc && r.len == blob_.len) {
            resident_.active        = true;
            resident_.await_pattern = false;
            return;
        }
    }
    for (const BlobAnswer& a : kBlobAnswers) {
        if (a.crc != blob_.crc || a.len != blob_.len) continue;
        blob_.answer[0]  = a.low;
        blob_.answer[1]  = a.high;
        blob_.answer_len = a.bytes;
        return;
    }
}

// Команды залитого резидента. true - команду обслужил он; чужая завершает
// резидента, и её разбирает прошивка обычным порядком.
bool GsDevice::resident_command(uint8_t value) {
    if (resident_.await_pattern) {
        // Поддиалог после блока состояния: #FF - больше ничего не надо,
        // иначе это номер позиции и плеер ждёт килобайт паттерна.
        resident_.await_pattern = false;
        if (value != kResidentNoPattern) arm_pattern(value);
        return true;
    }
    switch (value) {
        case kResidentStateVolume:
            // #EF - то же, но сперва громкость из регистра данных: плеер
            // кладёт её туда перед командой, карта применяет подпрограммой
            // ПЗУ #C30A. Регулятор Z-Player 3.x/5.x идёт этим путём, не #2A.
            module_volume_ = clamp_u8(ex_.arg, kModuleVolumeMax);
            [[fallthrough]];
        case kResidentState:
            std::memcpy(telemetry_, telemetry_staged_, sizeof(telemetry_));
            // Бит "не менялось" взводится при выдаче, как это делает
            // прошивка (#C8B3: отдать, затем set 7 в переменной). Без
            // него плеер считает, что нота сменилась на каждом опросе,
            // то есть полсотни раз в секунду.
            for (uint8_t c = 0; c < kModuleChannels; ++c) {
                const uint8_t n = telemetry_[kTelemetryNotes + c];
                if (n == resident_.served_note[c]) {
                    telemetry_[kTelemetryNotes + c] = static_cast<uint8_t>(n | kNoteUnchanged);
                } else {
                    resident_.served_note[c] = n;
                }
            }
            respond(telemetry_, static_cast<uint8_t>(sizeof(telemetry_)));
            resident_.await_pattern = true;
            return true;
        case kResidentSetPosition:
            // Ответа нет: настоящий встаёт на позицию и выходит в
            // прошивку, после чего плеер заливает его заново.
            resident_.active = false;
            return true;
        default:
            // Чужая команда завершает резидента - дальше её обслуживает
            // прошивка.
            resident_.active = false;
            return false;
    }
}

} // namespace devices::gs
