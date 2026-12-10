// SPDX-License-Identifier: MIT
// Прошивка карты: память карты (#13..#1D) и остальной набор команд.
#include "util/crc32.h"

#include "devices/gs/gs_commands.h"

namespace devices::gs {

// Память и процессор карты, #13..#1D. Процессора и ОЗУ карты нет: команда
// съедает ровно свои байты, записанное пропадает, чтение отдаёт известные
// переменные ПЗУ, прочее - ноль. Следующая команда получит свои аргументы.
Event GsDevice::card_memory_command(uint8_t value) {
    Event event = Event::None;
    switch (value) {
        case kCmdJump: // SD ADR.L / SC / WC / SD ADR.H
            // Запуск залитой программы. Загрузчик модуля заменяет собой
            // команду #30: дальше в порт данных пойдёт модуль.
            ex_.tail_word = ex_.arg; // ADR.L; старший байт придёт хвостом
            ex_.tail_left = 1;
            // Вид потока решается здесь, а не на хвосте с адресом: поток
            // открывается этой командой. Проигрыватель MIDI тоже зовёт
            // приёмник ПЗУ, но за ним идёт .mid, поэтому он проверяется
            // первым.
            last_blob_len_ = blob_.len;
            last_blob_crc_ = blob_.crc;
            if (blob_is_midi()) {
                blob_.is_loader   = false;
                blob_.midi_loaded = true;
                midi_.active      = true;
                midi_.ready       = false;
                stream_           = Stream::Midi;
                stream_bytes_     = 0;
                event             = Event::StreamBegin;
            } else if (blob_.is_loader) {
                blob_.is_loader = false;
                stream_         = Stream::Module;
                stream_bytes_   = 0;
                event           = Event::StreamBegin;
            }
            break;
        case kCmdPoke20: // SD ADR.L / SC / WC / SD Byte
            ex_.tail_left = 1;
            break;
        case kCmdLoadDe: // SD E / SC / WC / SD D
            ex_.de        = ex_.arg;
            ex_.tail_left = 1;
            blob_restart(); // адрес задан - началась новая заливка
            break;
        case kCmdPeek: // SD ADR.L / SC / WD / SD ADR.H / GD Byte
            ex_.tail_word = ex_.arg;
            ex_.tail_left = 1;
            break;
        case kCmdPoke: // SD Byte / SC / WC / SD ADR.L / SD ADR.H
            ex_.tail_left = 2;
            break;
        case kCmdLoadBlock: // SD LEN.L / SC / SD LEN.H, ADR.L, ADR.H / SD x LEN
        case kCmdGetBlock:  // SD LEN.L / SC / SD LEN.H, ADR.L, ADR.H / GD x LEN
            ex_.tail_word = ex_.arg;
            ex_.tail_left = kBlockTailBytes;
            break;
        case kCmdPokeDe: { // SD Byte / SC
            // Байт заливаемой программы. Сам он нам не нужен, но по трём
            // подряд видно, зовёт ли программа приёмник потока из ПЗУ
            // карты: `call #0C09` это CD 09 0C.
            blob_.window = ((blob_.window << 8) | ex_.arg) & 0xffffffu;
            if (blob_.window == kBlobLoaderCall) blob_.is_loader = true;
            // Правимое место входит в сумму нулём. Смещения возрастают, так
            // что хватает указателя на ближайшее.
            uint8_t counted = ex_.arg;
            if (blob_.skip_at < kMidiPatchCount && blob_.len == kMidiPatchOffsets[blob_.skip_at]) {
                // Байты, которые плеер подставляет под файл.
                switch (blob_.skip_at) {
                    case 0: // #62D - разрешение, младший
                        blob_.facts.division = static_cast<uint16_t>((blob_.facts.division & 0xff00u) | ex_.arg);
                        break;
                    case 1: // #62E - разрешение, старший
                        blob_.facts.division = static_cast<uint16_t>((blob_.facts.division & 0x00ffu) | (ex_.arg << 8));
                        break;
                    case 2: // #63C - что это, не выяснено; плеер кладёт #FF
                        break;
                    case 3: // #76B - смещение первой дорожки
                        blob_.facts.first_track = ex_.arg;
                        break;
                    case 4: // #7BC - число дорожек
                        blob_.facts.track_count = ex_.arg;
                        break;
                    case 5: // #853 - длина файла, младший
                        blob_.facts.file_length = static_cast<uint16_t>((blob_.facts.file_length & 0xff00u) | ex_.arg);
                        break;
                    default: // #854 - длина файла, старший
                        blob_.facts.file_length = static_cast<uint16_t>((blob_.facts.file_length & 0x00ffu) | (ex_.arg << 8));
                        break;
                }
                ++blob_.skip_at;
                counted = 0;
            }
            blob_.crc = util::crc32_update(blob_.crc, &counted, 1);
            ++blob_.len;
            break;
        }
        case kCmdIncDe: // SC
            ++ex_.de;
            break;
        case kCmdPeekDe: // SC / GD Byte
            respond_u8(mem_peek(ex_.de));
            break;
        case kCmdPeek20: // SD ADR.L / SC / GD Byte
            respond_u8(mem_peek(static_cast<uint16_t>(kPeek20Base | ex_.arg)));
            break;
    }
    return event;
}

// Команды прошивки карты: всё, что не эффекты и не память карты.
Event GsDevice::firmware_command(uint8_t value) {
    Event event = Event::None;
    switch (value) {
        case kCmdResetFlags:
        case kCmdResetFlags2:
        case kCmdReinit:
            // Поток не трогают: закрывают его только #D2, #F3 и #F4.
            break;

        case kCmdWarmReset:
        case kCmdColdReset:
            reset();
            event = Event::Reset;
            break;

        case kCmdBusyOn:
            hx_busy_ = true;
            break;
        case kCmdBusyOff:
            hx_busy_ = false;
            break;

        case kCmdGetHx:
            // Регистр HX. По руководству значим только бит 7 - флаг
            // занятости.
            respond_u8(hx_busy_ ? kHxBusyBit : 0u);
            break;

        case kCmdTotalRam:
        case kCmdFreeRam:
            // Свободно столько же, сколько всего: модуль ложится в свой
            // приёмный буфер, объявленную память ничто не расходует.
            respond_u24(kDeclaredRamBytes);
            break;
        case kCmdPages:
            respond_u8(kDeclaredPages);
            break;

        case kCmdDataOn:
            // Установить регистр данных в 0xFF: проверка связи, софт
            // подаёт команду и ждёт 0xFF в GSDAT.
            respond_u8(0xffu);
            break;

        // --- Прямой вывод в ЦАП и громкости, #01..#0B ---
        //
        // Низкоуровневая группа: тишина, громкость канала, байт в ЦАП.
        // Принимаются молча, звука по ним нет (нужен отдельный источник в
        // микшере). Аргументы съедаются, состояние "выполнено". В счётчик
        // неопознанных не идут, сколько их пришло - видно в command_count.
        case kCmdSetSilence:
        case kCmdSetLowVolume:
        case kCmdSetHighVolume:
        case kCmdSetE3Bits:
        case kCmdOutVolumePort:
        case kCmdSendToDac:
        case kCmdSendToDacVol:
        case kCmdSetByteVolume: // ccvvvvvv
        case kCmdDacOutput:
        case kCmdDacAndVolume:
            break;

        case kCmdOutPort:
            // Порт назван аргументом, значение придёт хвостом.
            ex_.tail_word = static_cast<uint8_t>(ex_.arg & kInnerPortMask);
            ex_.tail_left = 1;
            break;
        case kCmdInPort:
            // Порт назван аргументом, ответ читается сразу; ответ перекрывает
            // биты, выставленные чтением #0A/#0B.
            respond_u8(inner_read(ex_.arg));
            break;
        case kCmdOutPort0:
            // Частный случай записи в регистр страниц.
            inner_write(kInnerPortPages, ex_.arg);
            break;

        // Громкость проигрывания модуля, #00..#40. #2A/#35: прежнее значение -
        // регистром вывода, а не ответом: карта кладёт его в #03 до забора
        // аргумента, бит данных после команды снят, софт читает без ожидания.
        case kCmdModuleVolume:
        case kCmdModuleVolumeAlt:
            ex_.out_reg    = module_volume_;
            module_volume_ = clamp_u8(ex_.arg, kModuleVolumeMax);
            event          = Event::Volume;
            break;

        case kCmdStreamOpen:
            // Поток открыт раньше (#30, #38, #3E, #13); #D1 без них софт
            // шлёт и вхолостую.
            break;

        case kCmdLoadModule:
            // SC #30 / WC / GD handle, затем #D1. Номер модуля всегда 1.
            stream_       = Stream::Module;
            stream_bytes_ = 0;
            respond_u8(1);
            event = Event::StreamBegin;
            break;

        // --- Обратная связь плееру ---
        //
        // Позиция в order-листе, строка паттерна и их смесь. Софт делает
        // AND #3F для строки и пару RLCA для позиции.
        case kCmdSongPosition:
            respond_u8(order_);
            break;
        case kCmdPatternPosition:
            respond_u8(row_);
            break;
        case kCmdMixPosition:
            respond_u8(static_cast<uint8_t>(((order_ & kMixOrderBits) << kMixOrderLsb) | (row_ & kMixRowMask)));
            break;

        // --- Настройки плеера, #6A и #6B ---
        //
        // Из дополнения руководства: #6A - не останавливаться по F00 в модуле,
        // #6B - релупер (обход зависания GS на очень коротких петлях). Трекеру
        // не нужны, разбор съедает аргументы.
        case kCmdPlayerMode:
            break;
        case kCmdRelooper:
            // Младший байт длины приходит до кода, старший может прийти
            // хвостом. Не пришёл - хвост бросает следующая команда. Её
            // аргумент, записанный раньше неё, будет принят за старший байт.
            // Короткая форма без аргументов - хвоста нет.
            ex_.tail_left = ex_.has_arg ? 1u : 0u;
            break;

        case kCmdPlayModule:
            play_from_ = 0;
            event      = Event::Play;
            break;
        case kCmdJumpPosition:
            play_from_ = ex_.arg;
            event      = Event::Play;
            break;
        case kCmdStopModule:
            event = Event::Stop;
            break;
        case kCmdContModule:
            event = Event::Resume;
            break;

        case kCmdStreamClose:
            if (stream_ != Stream::None) {
                // Модуль и MIDI держат бит команды до конца разбора (остановка
                // прежнего движка - десятки миллисекунд), отпускает платформа
                // (hold_parse_done). Сэмплу разбирать нечего - удержания нет.
                if (stream_ == Stream::Module || stream_ == Stream::Midi) hold_parse_begin();
                fx_loading_ = kFxNone;
                stream_     = Stream::None;
                event       = Event::StreamEnd;
            }
            break;

        default:
            // Неопознанная команда запоминается: по ним видно, чего плеерам
            // под GS ещё не хватает.
            unknown_cmd_ = value;
            ++unknown_count_;
            break;
    }
    return event;
}

} // namespace devices::gs
