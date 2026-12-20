// SPDX-License-Identifier: MIT
// Эффекты: каналы сэмплов, прямой запуск, команды #38..#49, #80..#AB.
#include "devices/gs/gs_commands.h"

namespace devices::gs {

void GsDevice::fx_forget_all() {
    for (FxSample& s : fx_) {
        s.length = 0;
    }
    fx_count_   = 0;
    fx_loading_ = kFxNone;
    fx_active_  = 0;
}

// Занятые каналы: запущенные и не освобождённые, кроме доигравших сами.
uint8_t GsDevice::fx_busy() const {
    uint8_t busy = fx_active_;
    if (fx_ended_ == nullptr) return busy;
    for (uint8_t c = 0; c < kFxChannels; ++c) {
        const uint8_t bit = static_cast<uint8_t>(1u << c);
        if ((busy & bit) != 0 && fx_ended_[c].load(std::memory_order_relaxed) == fx_seq_[c]) busy &= static_cast<uint8_t>(~bit);
    }
    return busy;
}

// Куда поставить сэмпл. Порядок из руководства: сперва свободный канал
// среди SeekFirst, потом свободный среди SeekLast, и только если свободных
// нет - самый низкоприоритетный из SeekLast, и то лишь когда наш приоритет
// выше.
//
// Биты масок - прямым порядком, бит 0 это канал 0: замерено запуском по
// одному биту на ПЗУ 1.08. Старшая половина маски не выбирает ничего.
uint8_t GsDevice::pick_fx_channel(const FxSample& s) const {
    const uint8_t busy  = fx_busy();
    const uint8_t first = static_cast<uint8_t>(s.seek_first & kFxChannelMask);
    const uint8_t last  = static_cast<uint8_t>(s.seek_last & kFxChannelMask);
    for (uint8_t c = 0; c < kFxChannels; ++c) {
        const uint8_t bit = static_cast<uint8_t>(1u << c);
        if ((first & bit) != 0 && (busy & bit) == 0) return c;
    }
    for (uint8_t c = 0; c < kFxChannels; ++c) {
        const uint8_t bit = static_cast<uint8_t>(1u << c);
        if ((last & bit) != 0 && (busy & bit) == 0) return c;
    }
    uint8_t victim = kFxNoChannel;
    uint8_t lowest = 0xffu;
    for (uint8_t c = 0; c < kFxChannels; ++c) {
        const uint8_t bit = static_cast<uint8_t>(1u << c);
        if ((last & bit) == 0) continue;
        if (victim == kFxNoChannel || fx_ch_priority_[c] < lowest) {
            victim = c;
            lowest = fx_ch_priority_[c];
        }
    }
    if (victim == kFxNoChannel || s.priority <= lowest) return kFxNoChannel;
    return victim;
}

// Пустить сэмпл в названный канал: #39 канал выбрал сам, #80-#9B его
// назвал. Общее - заполнить заявку и запомнить приоритет, по которому
// канал потом можно будет отнять.
Event GsDevice::arm_fx_start(uint8_t channel, uint8_t handle, uint8_t note, uint8_t volume) {
    const FxSample* s = current_slot(handle);
    if (s == nullptr || s->length == 0) return Event::None;
    fx_ch_priority_[channel] = s->priority;
    fx_start_.channel        = channel;
    fx_start_.handle         = handle == 0 ? cur_fx_ : handle;
    fx_start_.note           = note == kFxKeepDefault ? s->note : note;
    fx_start_.volume         = volume == kFxKeepDefault ? s->volume : volume;
    fx_seq_[channel]         = static_cast<uint16_t>(fx_seq_[channel] + 1u);
    fx_start_.seq            = fx_seq_[channel];
    fx_snapshot(fx_start_, *s);
    fx_active_ |= static_cast<uint8_t>(1u << channel);
    return Event::FxPlay;
}

// Прямой запуск, #80-#9B. Номер сэмпла пришёл аргументом до кода, канал
// назван младшими битами, а нота и громкость - хвостом, и какие из них
// есть, говорят биты 3 и 4. Без хвоста запуск идёт сразу.
// Хвост прямого запуска: по руководству сперва нота, потом громкость.
// Событие отсюда уходит отложенным - у записи в регистр данных своего
// возврата нет, его забирает платформа через take_event().
void GsDevice::direct_play_tail(uint8_t value) {
    if ((last_cmd_ & kWithNoteBit) != 0 && fx_start_.note == kFxKeepDefault) {
        fx_start_.note = clamp_u8(value, kNoteMax);
    } else {
        fx_start_.volume = clamp_u8(value, kModuleVolumeMax);
    }
    if (ex_.tail_left == 0) pending_event_ = arm_fx_start(fx_start_.channel, fx_pending_handle_, fx_start_.note, fx_start_.volume);
}

Event GsDevice::direct_play(uint8_t value) {
    const uint8_t tail = static_cast<uint8_t>(((value & kWithNoteBit) != 0 ? 1u : 0u) + ((value & kWithVolumeBit) != 0 ? 1u : 0u));
    if (tail == 0) {
        return arm_fx_start(static_cast<uint8_t>(value & kDirectChanMask), ex_.arg, kFxKeepDefault, kFxKeepDefault);
    }
    // Номер и канал ждут хвоста, заявку отправит direct_play_tail.
    fx_pending_handle_ = ex_.arg;
    fx_start_.channel  = static_cast<uint8_t>(value & kDirectChanMask);
    fx_start_.note     = kFxKeepDefault;
    fx_start_.volume   = kFxKeepDefault;
    ex_.tail_left      = tail;
    return Event::None;
}

// Команды эффектов: прямой запуск и смена на лету ловятся масками до
// разбора, это 24 кода, и развёрнутыми ветвями они стоили бы килобайт
// кода. false - код не эффектов.
bool GsDevice::fx_command(uint8_t value, Event* event_out) {
    Event& event = *event_out;
    if ((value & kDirectPlayMask) == kDirectPlayCode) {
        event = direct_play(value);
        return true;
    }
    if ((value & kChannelSetMask) == kChannelSetCode) {
        // Смена ноты или громкости канала на лету. Значение - аргументом до
        // кода. По руководству команда действует и на сэмпл, и на модуль; у
        // нас модуль играет трекером, мимо каналов карты, поэтому до него
        // она не доходит.
        //
        // Бит 3 здесь значит обратное тому, что у прямого запуска: #A0-#A3
        // меняют ноту, #A8-#AB громкость.
        fx_start_.channel = static_cast<uint8_t>(value & kDirectChanMask);
        if ((value & kChannelSetVolumeBit) == 0) {
            fx_start_.note = clamp_u8(ex_.arg, kNoteMax);
            event          = Event::FxSetNote;
        } else {
            fx_start_.volume = clamp_u8(ex_.arg, kModuleVolumeMax);
            event            = Event::FxSetVolume;
        }
        return true;
    }
    switch (value) {
        case kCmdSetCurFx:
            ex_.out_reg = cur_fx_;
            cur_fx_     = ex_.arg;
            break;

        // --- Громкости эффектов, #2B и #3D ---
        //
        // Две переменные карты (#40A5 и #40A6 в ОЗУ 1.08): обе режутся по #40
        // и отдают прежнее значение регистром вывода.
        case kCmdFxMasterVolume:
            ex_.out_reg       = fx_master_volume_;
            fx_master_volume_ = clamp_u8(ex_.arg, kModuleVolumeMax);
            fx_volume_eff_    = fx_master_volume_;
            break;
        case kCmdFxVolume:
            ex_.out_reg    = fx_volume_;
            fx_volume_     = clamp_u8(ex_.arg, kModuleVolumeMax);
            fx_volume_eff_ = fx_volume_;
            break;

        // --- Параметры текущего сэмпла (CurFX), #40..#49 ---
        //
        // Сэмпла нет - аргумент съедается. ПЗУ 1.08: нота режется по 95,
        // громкость по #40, остальное проходит байтом как есть (руководство
        // обещает #00..#40 и #01..#FE). Прежнее значение в регистр вывода
        // кладут #42, #45, #46 и #47, остальные его не трогают.
        case kCmdFxNote:
        case kCmdFxVolumeOne:
        case kCmdFxFinetune:
        case kCmdFxPriority:
        case kCmdFxSeekFirst:
        case kCmdFxSeekLast: {
            FxSample* s = current_slot(0);
            if (s == nullptr) break;
            // Шесть команд отличаются только полем, потолком и тем,
            // отдают ли прежнее значение. Развёрнутыми ветвями это
            // полкилобайта кода.
            uint8_t* field = &s->seek_last;
            uint8_t max    = 0xffu;
            switch (value) {
                case kCmdFxNote:
                    field = &s->note;
                    max   = kNoteMax;
                    break;
                case kCmdFxVolumeOne:
                    field = &s->volume;
                    max   = kModuleVolumeMax;
                    break;
                case kCmdFxFinetune:
                    field = &s->finetune;
                    break;
                case kCmdFxPriority:
                    field = &s->priority;
                    break;
                case kCmdFxSeekFirst:
                    field = &s->seek_first;
                    break;
                default:
                    break; // kCmdFxSeekLast
            }
            if (value != kCmdFxNote && value != kCmdFxVolumeOne) ex_.out_reg = *field;
            *field = clamp_u8(ex_.arg, max);
            break;
        }
        // #39 Play FX. Номер сэмпла аргументом, ноль - текущий. Канал
        // выбирается здесь, звук только исполняет: выбор - протокол.
        case kCmdPlayFx: {
            const FxSample* s = current_slot(ex_.arg);
            if (s == nullptr || s->length == 0) break;
            const uint8_t ch = pick_fx_channel(*s);
            if (ch == kFxNoChannel) break; // приоритета не хватило
            event = arm_fx_start(ch, ex_.arg, kFxKeepDefault, kFxKeepDefault);
            break;
        }

        // #3A: по руководству бит 7 маски - канал 0, порядок перевёрнут;
        // замером не проверено. Маска #FF гасит всё при любом порядке.
        case kCmdStopFx: {
            uint8_t mask = 0;
            for (uint8_t c = 0; c < kFxChannels; ++c) {
                if ((ex_.arg & (0x80u >> c)) != 0) mask |= static_cast<uint8_t>(1u << c);
            }
            fx_stop_mask_  = mask;
            fx_active_    &= static_cast<uint8_t>(~mask);
            event          = Event::FxStop;
            break;
        }

        // Границы петли приходят тремя байтами: LEN.L аргументом до кода,
        // LEN.M и LEN.H хвостом после.
        case kCmdFxLoopBegin:
        case kCmdFxLoopEnd:
            ex_.tail_word = ex_.arg;
            ex_.tail_left = kLoopTailBytes;
            break;

        // #38 и #3E: заливка сэмпла эффекта. Карта сама выделяет место и
        // отдаёт номер, адресов игра не называет. Байты идут тем же
        // потоком, что и модуль, до #D2.
        //
        // Умолчания из руководства - здесь: #39 запускает сэмпл и без
        // команд #40-#49.
        case kCmdLoadFx:
        case kCmdLoadFxExt: {
            if (fx_count_ >= kFxSamplesMax) {
                // Места нет: отдаём номер вне таблицы, поток не открываем.
                // Настоящая карта отказала бы нехваткой памяти. CurFX
                // гасится: иначе команды параметров отвергнутого и #39 с
                // нулём ("текущий") портили бы и играли последний принятый.
                respond_u8(kFxNone);
                cur_fx_ = 0;
                ++fx_refused_;
                break;
            }
            const uint8_t handle = ++fx_count_;
            FxSample& s          = fx_[handle - 1];
            s                    = FxSample{};
            s.note               = kFxDefaultNote;
            s.volume             = kFxDefaultVolume;
            s.seek_first         = kFxDefaultSeek;
            s.seek_last          = kFxDefaultSeek;
            s.priority           = kFxDefaultPriority;
            // #3E со знаком только при аргументе #01: без него он тот же #38.
            s.signed_pcm = value == kCmdLoadFxExt && ex_.arg == 0x01u;
            cur_fx_      = handle; // руководство: CurFX становится номером
            fx_loading_  = handle;
            event        = open_stream(s.signed_pcm ? Stream::FxSigned : Stream::FxUnsigned);
            respond_u8(handle);
            break;
        }
        default:
            return false;
    }
    return true;
}

} // namespace devices::gs
