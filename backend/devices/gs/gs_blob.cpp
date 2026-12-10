// SPDX-License-Identifier: MIT
// Залитые программы: проигрыватель MIDI, резидент Z-Player, узнанные пробы.
#include <cstring>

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
            ex_.block_ptr  = resident_.module_image + at;
            ex_.block_left = kPatternBytes;
            ++pattern_served_;
            refresh_data_status();
            return;
        }
    }
    ex_.zeros_left = kPatternBytes;
    refresh_data_status();
}

// Залитое - проигрыватель MIDI? Сумма считается в обход семи мест, которые
// плеер правит под файл.
bool GsDevice::blob_is_midi() const {
    return blob_.len == kMidiBlobLen && blob_.crc == kMidiBlobCrc;
}

// Команды залитого проигрывателя MIDI; ответы - из разбора плеера.
Event GsDevice::midi_command(uint8_t value) {
    if (midi_.await_state_arg) {
        // Аргумент #01: первая дорожка видимого окна.
        midi_.await_state_arg = false;
        const uint8_t first   = value;
        uint8_t above         = 0;
        uint8_t below         = 0;
        for (uint8_t i = 0; i < midi_.track_count; ++i) {
            const uint8_t flag = midi_.tracks != nullptr ? midi_.tracks[i] : 0u;
            if (i < first) {
                above |= flag;
            } else if (i >= static_cast<uint8_t>(first + kMidiStateRows)) {
                below |= flag;
            }
        }
        midi_state_[0] = above;
        for (uint8_t r = 0; r < kMidiStateRows; ++r) {
            const uint8_t track = static_cast<uint8_t>(first + r);
            midi_state_[1 + r]  = (midi_.tracks != nullptr && track < midi_.track_count) ? midi_.tracks[track] : 0u;
        }
        midi_state_[1 + kMidiStateRows] = below;
        ex_.block_ptr                   = midi_state_;
        ex_.block_left                  = kMidiStateBytes;
        refresh_data_status();
        return Event::None;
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
            refresh_data_status();
            return Event::MidiFrame;
        case kMidiCmdState: // следующий код - аргумент
            midi_.await_state_arg = true;
            return Event::None;
        case kMidiCmdReady: // ноль - файл разобран, таблицы готовы
            respond_u8(midi_.ready ? 0u : kMidiNotReady);
            return Event::None;
        case kMidiCmdNames:
            if (midi_names_ != nullptr) {
                ex_.block_ptr  = midi_names_;
                ex_.block_left = kMidiNamesBytes;
            } else {
                ex_.zeros_left = kMidiNamesBytes;
            }
            refresh_data_status();
            return Event::None;
        case kMidiCmdInfo:
            if (midi_info_ != nullptr) {
                ex_.block_ptr  = midi_info_;
                ex_.block_left = kMidiInfoBytes;
            } else {
                ex_.zeros_left = kMidiInfoBytes;
            }
            refresh_data_status();
            return Event::None;
        default:
            midi_.active = false;
            return Event::None;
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
