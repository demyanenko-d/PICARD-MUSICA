// SPDX-License-Identifier: MIT
// Обмен с машиной: регистры, ответы, хвосты команд, внутренние порты, разбор кода команды.
#include "devices/gs/gs_device.h"

#include <cstring>

#include "platform/hot_path.h"
#include "util/crc32.h"

#include "devices/gs/gs_commands.h"

namespace devices::gs {

void GsDevice::reset() {
    status_       = kStatusIdle;
    last_cmd_     = 0;
    ex_           = Exchange{};
    stream_       = Stream::None;
    stream_bytes_ = 0;
    blob_restart();
    midi_     = Midi{};
    resident_ = Resident{};
    std::memset(midi_state_, 0, sizeof(midi_state_));
    std::memset(resident_.served_note, 0xff, sizeof(resident_.served_note)); // первая выдача будет "сменилась"
    hx_busy_           = false;
    cur_fx_            = 0;
    fx_count_          = 0;
    fx_loading_        = kFxNone;
    fx_active_         = 0;
    fx_stop_mask_      = 0;
    fx_pending_handle_ = 0;
    pending_event_     = Event::None;
    fx_start_          = FxStart{};
    std::memset(fx_ch_priority_, 0, sizeof(fx_ch_priority_));
    // Таблица сэмплов не стирается: читают её только через fx_slot, а тот
    // пускает номера не дальше fx_count_, обнулённого выше; новую запись
    // стирает #38.
    module_volume_    = kModuleVolumeMax; // карта включается на полной громкости
    fx_master_volume_ = kFxVolumeDefault;
    fx_volume_        = kFxVolumeDefault;
    fx_volume_eff_    = kFxVolumeDefault;
    // unknown_* не сбрасываются: это мера покрытия за всё время работы.
}

void GsDevice::abort_exchange() {
    drop_pending_exchange();
    ex_           = Exchange{};
    stream_       = Stream::None;
    stream_bytes_ = 0;
    fx_loading_   = kFxNone;
    blob_restart();
    midi_     = Midi{};
    resident_ = Resident{};
    std::memset(resident_.served_note, 0xff, sizeof(resident_.served_note));
    hx_busy_       = false;
    pending_event_ = Event::None;
}

void GsDevice::blob_restart() {
    blob_     = Blob{};
    blob_.crc = util::kCrc32Init;
}

void GsDevice::respond(const uint8_t* bytes, uint8_t n) {
    if (n > sizeof(ex_.resp)) {
        n = sizeof(ex_.resp);
    }
    std::memcpy(ex_.resp, bytes, n);
    ex_.resp_n   = n;
    ex_.resp_pos = 0;
    refresh_data_status(); // софт ждёт на бите данных (WN)
}

void GsDevice::respond_u24(uint32_t v) {
    const uint8_t b[3] = {static_cast<uint8_t>(v & 0xffu), static_cast<uint8_t>((v >> 8) & 0xffu), static_cast<uint8_t>((v >> 16) & 0xffu)};
    respond(b, 3);
}

void GsDevice::respond_u8(uint8_t v) {
    respond(&v, 1);
}

bool GsDevice::write_data(uint8_t value) {
    last_data_ = value; // порт связи #02 отдаёт его обратно
    // Хвост команды разбирается раньше потока: #13 открывает поток, а
    // старший байт адреса приходит уже после него, и в модуль он не идёт.
    // Вне этого случая хвост и поток не встречаются - команда посреди
    // потока проглатывается целиком.
    if (ex_.tail_left > 0) {
        take_tail(value);
        return false;
    }
    if (stream_ != Stream::None) {
        // Бит данных остаётся снятым: "байт принят, давай следующий".
        // Обратного давления (взвести бит при забитом кольце приёма)
        // нет.
        ++stream_bytes_;
        return true;
    }
    if (ex_.sink_left > 0) {
        --ex_.sink_left;
        return false;
    }
    // Вне потока запись в регистр данных - аргумент будущей команды:
    // софт кладёт их до подачи кода (SD ... SC).
    if (!ex_.has_arg) {
        ex_.arg     = value;
        ex_.has_arg = true;
    }
    // Бит данных взведён до следующей команды (замер ПЗУ 1.08; Z-Player 5.1
    // опознаёт по нему карту, #D1E8).
    ex_.data_pending = true;
    refresh_data_status();
    return false;
}

void GsDevice::set_telemetry(uint8_t order, uint8_t row, const uint8_t notes[kModuleChannels], const uint8_t levels[kModuleChannels], uint8_t speed,
                             bool playing) {
    uint8_t* const t   = telemetry_staged_;
    t[kTelemetryOrder] = order;
    t[kTelemetryRow]   = static_cast<uint8_t>(row & 0x3fu); // плеер всё равно маскирует
    bool sounding      = false;
    for (uint8_t c = 0; c < kModuleChannels; ++c) {
        // Уровень канала карта отдаёт отсчётом вокруг средней точки #80;
        // плеер рисует столбик как половину отклонения. Тишина - ровно #80.
        const uint8_t v         = clamp_u8(levels[c], kChannelVolumeMax);
        t[kTelemetryLevels + c] = v == 0 ? kSilenceLevel : static_cast<uint8_t>(kSilenceLevel + v);
        if (v != 0) sounding = true;
        // Молчащий канал карта объявляет значением 127, а не последней
        // сыгранной нотой. Старший бит у ноты свой (признак "не менялось"),
        // поэтому в неё он попасть не должен.
        uint8_t note = notes[c];
        if (v == 0 || note >= kNoteNoneIn || note > kNoteSilent) note = kNoteSilent;
        t[kTelemetryNotes + c] = note;
    }
    t[kTelemetrySpeed] = playing ? static_cast<uint8_t>((speed & 0x7fu) | (sounding ? 0x80u : 0u)) : 0u;
}

// Очередной байт хвоста команды.
void GsDevice::take_tail(uint8_t value) {
    const bool first_tail_byte = ex_.tail_left == kBlockTailBytes;
    --ex_.tail_left;
    // Хвост прямого запуска: по руководству сперва нота, потом громкость.
    // Событие отсюда уходит отложенным - у записи в регистр данных своего
    // возврата нет, его забирает платформа через take_event().
    if ((last_cmd_ & kDirectPlayMask) == kDirectPlayCode) {
        if ((last_cmd_ & kWithNoteBit) != 0 && fx_start_.note == kFxKeepDefault) {
            fx_start_.note = clamp_u8(value, kNoteMax);
        } else {
            fx_start_.volume = clamp_u8(value, kModuleVolumeMax);
        }
        if (ex_.tail_left == 0) {
            pending_event_ = arm_fx_start(fx_start_.channel, fx_pending_handle_, fx_start_.note, fx_start_.volume);
        }
        return;
    }
    switch (last_cmd_) {
        case kCmdOutPort:
            // Вторая фаза #10: SD Port / SC #10 / WC / SD Data.
            inner_write(static_cast<uint8_t>(ex_.tail_word), value);
            break;
        case kCmdLoadBlock:
        case kCmdGetBlock:
            // Первый байт хвоста - LEN.H, адрес не нужен.
            if (first_tail_byte) ex_.tail_word = make_word(static_cast<uint8_t>(ex_.tail_word), value);
            if (ex_.tail_left == 0) {
                if (last_cmd_ == kCmdLoadBlock) {
                    ex_.sink_left = ex_.tail_word;
                } else {
                    ex_.zeros_left = ex_.tail_word;
                    refresh_data_status();
                }
            }
            break;
        case kCmdPeek:
            // SD ADR.L / SC #17 / WD / SD ADR.H / GD Byte.
            respond_u8(mem_peek(make_word(static_cast<uint8_t>(ex_.tail_word), value)));
            break;
        case kCmdLoadDe:
            // SD E / SC #18 / WC / SD D.
            ex_.de = make_word(static_cast<uint8_t>(ex_.de), value);
            break;
        case kCmdFxLoopBegin:
        case kCmdFxLoopEnd: {
            // SD LEN.L / SC код / SD LEN.M / SD LEN.H.
            if (ex_.tail_left > 0) {
                ex_.tail_word = make_word(static_cast<uint8_t>(ex_.tail_word), value);
                break;
            }
            FxSample* s = current_slot(0);
            if (s == nullptr) break;
            const uint32_t len = static_cast<uint32_t>(ex_.tail_word) | (static_cast<uint32_t>(value) << 16);
            if (last_cmd_ == kCmdFxLoopBegin) {
                // Старший байт #FF - это не адрес, а признак "петли нет".
                // Границу в таком случае не трогаем: читать её некому.
                s->loop = value != kLoopOffHigh;
                if (s->loop) s->loop_begin = len;
            } else {
                s->loop_end = len;
            }
            break;
        }
        case kCmdJump:
            // Адрес запуска собран целиком - здесь и решается, узнали ли
            // мы залитую программу.
            arm_blob_answer();
            break;
        default:
            // #6B (старший байт длины), #16 (адрес), #1C (байт): значение
            // не нужно.
            break;
    }
}

SOUNDSINTH_HOT_PATH_ATTR("gs_peek_data")
uint8_t GsDevice::peek_data() const {
    if (ex_.block_left > 0) {
        return *ex_.block_ptr;
    }
    if (ex_.zeros_left > 0) {
        return 0;
    }
    return ex_.resp_pos < ex_.resp_n ? ex_.resp[ex_.resp_pos] : ex_.out_reg;
}

SOUNDSINTH_HOT_PATH_ATTR("gs_read_data")
uint8_t GsDevice::read_data() {
    // Байт - тот же, что показал peek_data; дальше - продвинуть источник.
    // Отдавать нечего - читается регистр вывода: у настоящей карты он
    // физический, содержимое переживает конец ответа.
    const uint8_t byte = peek_data();
    if (ex_.block_left > 0) {
        ex_.out_reg = *ex_.block_ptr++; // кусок принятого модуля, без копии
        --ex_.block_left;
    } else if (ex_.zeros_left > 0) {
        --ex_.zeros_left; // блок #15: вместо памяти карты нули
        ex_.out_reg = 0;
    } else if (ex_.resp_pos < ex_.resp_n) {
        ex_.out_reg = ex_.resp[ex_.resp_pos++];
    }
    refresh_data_status();
    return byte;
}

// --- Внутренние порты ---
//
// Два из них связаны с битами состояния, на этом построен детект: софт
// пишет известное значение в порт страниц, трогает #0A и проверяет, что
// бит данных стал его инверсией. Без #10/#11 такой детект объявляет карту
// отсутствующей.
void GsDevice::inner_write(uint8_t port, uint8_t value) {
    port         &= kInnerPortMask;
    inner_[port]  = value;
    switch (port) {
        case kInnerPortOut:
            // Регистр вывода в Spectrum: записанное отдаётся через GSDAT
            // (детект плеера). Бит данных взводится: так
            // карта сообщает, что байт готов (WN).
            respond_u8(value);
            break;
        case kInnerPortClearCommand:
            // Сброс бита команд - "команда выполнена".
            status_ &= static_cast<uint8_t>(~kCommandBit);
            break;
        case kInnerPortDataFromPages:
        case kInnerPortCommandFromVolume:
            apply_status_link(port);
            break;
        default:
            break;
    }
}

void GsDevice::apply_status_link(uint8_t port) {
    if (port == kInnerPortDataFromPages) {
        // Бит данных = инверсия бита 0 порта страниц.
        if ((inner_[kInnerPortPages] & kPagesDataBit) != 0u) {
            status_ &= static_cast<uint8_t>(~kDataBit);
        } else {
            status_ |= kDataBit;
        }
    } else {
        // Бит команд = бит 5 громкости четвёртого канала.
        if ((inner_[kInnerPortVolume4] & kVolumeCommandBit) != 0u) {
            status_ |= kCommandBit;
        } else {
            status_ &= static_cast<uint8_t>(~kCommandBit);
        }
    }
}

uint8_t GsDevice::inner_read(uint8_t port) {
    port &= kInnerPortMask;
    switch (port) {
        case kInnerPortCommand:
            return last_cmd_; // код последней команды от ZX
        case kInnerPortData:
            return last_data_; // последний байт данных от ZX
        case kInnerPortStatus:
            return status_; // слово состояния целиком
        case kInnerPortDataFromPages:
        case kInnerPortCommandFromVolume:
            apply_status_link(port); // эти два двигают биты и при чтении
            return inner_[port];
        default:
            return inner_[port];
    }
}

// Состояние по умолчанию для любой команды: выполнена, данных нет, бит
// команды не взводится. Недособранный хвост и блок прошлой команды
// бросаются.
void GsDevice::drop_pending_exchange() {
    status_          = kStatusIdle;
    ex_.block_left   = 0;
    ex_.block_ptr    = nullptr;
    ex_.data_pending = false;
    ex_.resp_n       = 0;
    ex_.resp_pos     = 0;
    ex_.tail_left    = 0;
    ex_.sink_left    = 0;
    ex_.zeros_left   = 0;
}

Event GsDevice::write_command(uint8_t value) {
    last_cmd_ = value;
    if (cmd_hist_[value] != kHistMax) ++cmd_hist_[value];
    drop_pending_exchange();

    // Пока поток открыт, карта его и разбирает, а не главный цикл: любая
    // команда, кроме конца потока и сброса, молча проглатывается. Так
    // устроен приёмник в ПЗУ, и на это опираются плееры - они шлют посреди
    // потока и #00, и #31, и ждут, что это ничего не изменит.
    if (stream_ != Stream::None && value != kCmdStreamClose && value != kCmdWarmReset && value != kCmdColdReset) {
        return Event::None;
    }

    const Event event = dispatch_command(value);
    // Аргументы съедены командой, кем бы она ни была обслужена: следующая
    // получила бы чужие. #D1 их хранит - это заголовок потока.
    if (value != kCmdStreamOpen) {
        ex_.arg     = 0;
        ex_.has_arg = false;
    }
    return event;
}

Event GsDevice::dispatch_command(uint8_t value) {
    // Залитая программа узнана и запущена: следующую команду исполняет она,
    // а не прошивка. Отдаём то, что отдала бы она, и на этом она завершается,
    // как и настоящая.
    if (blob_.answer_len != 0) {
        respond(blob_.answer, blob_.answer_len);
        blob_.answer_len = 0;
        return Event::None;
    }

    // #D2 блобу не команда: файл принимает приёмник ПЗУ, и блоб
    // возвращается в свой цикл уже после него.
    //
    // Пробу #02 при залитом, но не запущенном блобе ПЗУ 1.08 не обслуживает;
    // ответ не нулём - плеер обходится без MIDI.
    if (midi_.active && value != kCmdStreamClose) {
        const Event e = midi_command(value);
        if (midi_.active) return e;
        // Чужой код завершает блоб - дальше команду обслуживает прошивка.
        // Так же устроен и сам блоб.
    } else if (blob_.midi_loaded && value == kMidiCmdReady) {
        respond_u8(kMidiNotReady);
        return Event::None;
    }

    // Залит резидент: пока он жив, команды разбирает он, а не прошивка.
    if (resident_.active && resident_command(value)) return Event::None;

    Event event = Event::None;
    if (!fx_command(value, event)) event = (value >= kCmdJump && value <= kCmdPeek20) ? card_memory_command(value) : firmware_command(value);
    return event;
}

} // namespace devices::gs
