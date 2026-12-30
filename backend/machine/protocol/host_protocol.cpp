// SPDX-License-Identifier: MIT
#include "machine/protocol/host_protocol.h"

#include <atomic>
#include <cstring>

#include "platform/compiler.h"
#include "platform/hot_path.h"

// В SRAM - то, что зовут ISR записи и цикл Core1; редкое - во флеше.
// Флеш и PSRAM на одном QMI: промах кэша XIP во время догрузки сэмплов стоит микросекунд.

namespace machine::protocol {

namespace {

// Размер сектора в START - номер 0..3: kSectorBytesMin << номер.
constexpr uint8_t kSectorEnumCount = 4;
constexpr uint32_t kSectorBytesMin = 128;

// Имя платы с числами версии сборки (без суффикса -beta), ровно 16 байт
// без нуля, добито пробелами: это байты на шину, а не C-строка.
constexpr char kBoardText[]        = "PI-MUSICA V" SOUNDSINTH_VERSION_NUM_STR;
constexpr uint32_t kBoardNameBytes = 16;
static_assert(sizeof(kBoardText) - 1u < kBoardNameBytes, "the board name with the version leaves the last byte to the volume");
struct BoardName {
    uint8_t bytes[kBoardNameBytes];
};
constexpr BoardName make_board_name() {
    BoardName n{};
    for (uint32_t i = 0; i < kBoardNameBytes; ++i) {
        n.bytes[i] = static_cast<uint8_t>(i < sizeof(kBoardText) - 1u ? kBoardText[i] : ' ');
    }
    return n;
}
constexpr BoardName kBoardName = make_board_name();
static_assert(sizeof(kBoardName.bytes) <= HostProtocol::kMaxPayload, "the board name fits the frame");

uint8_t SOUNDSINTH_HOT_PATH(to_bcd8)(uint8_t v) {
    return static_cast<uint8_t>(((v / 10) << 4) | (v % 10));
}

void SOUNDSINTH_HOT_PATH(put_u16)(uint8_t* out, uint16_t v) {
    out[0] = static_cast<uint8_t>(v & 0xffu);
    out[1] = static_cast<uint8_t>(v >> 8);
}

void SOUNDSINTH_HOT_PATH(put_u32)(uint8_t* out, uint32_t v) {
    put_u16(out, static_cast<uint16_t>(v));
    put_u16(out + 2, static_cast<uint16_t>(v >> 16));
}

uint16_t SOUNDSINTH_HOT_PATH(get_u16)(const uint8_t* in) {
    return static_cast<uint16_t>(in[0] | (in[1] << 8));
}

uint32_t SOUNDSINTH_HOT_PATH(get_u32)(const uint8_t* in) {
    return static_cast<uint32_t>(get_u16(in)) | (static_cast<uint32_t>(get_u16(in + 2)) << 16);
}

// Кадр чтения: смещение и длина, затем их копии - вторая проверка сверх
// суммы: хост сверяет копии и при расхождении шлёт NAK.
constexpr uint8_t kReadOffset     = 0;
constexpr uint8_t kReadLength     = 4;
constexpr uint8_t kReadOffsetCopy = 6;
constexpr uint8_t kReadLengthCopy = 10;
constexpr uint8_t kReadArgBytes   = 12;
static_assert(kReadArgBytes <= HostProtocol::kMaxPayload, "the read frame fits the status frame");

// Быстрый путь: хост читает целыми секторами и отдаёт ровно 4096 байт, поэтому
// смещение кратно сектору и все 4096 есть в файле, иначе хост читает за концом.
// Короче 4096 просят только хвост файла. Порог длины задан протоколом.
constexpr uint16_t kFastReadMinBytes = 3072;

// Кадр START: [1..4] длина файла, [5] номер размера сектора, [6] флаги
// телеметрии, [7] порядок загрузки.
constexpr uint8_t kStartFileLength = 1;
constexpr uint8_t kStartSectorEnum = 5;
constexpr uint8_t kStartTelemetry  = 6;
constexpr uint8_t kStartLoadOrder  = 7;

} // namespace

// Не встраивается: сброс редкий, копия в poll только раздувала бы SRAM.
SOUNDSINTH_NOINLINE SOUNDSINTH_HOT_PATH_ATTR("hp_reset")
void HostProtocol::reset() {
    push_debug_event(DebugEventKind::Reset, 0, 0, 0);

    // Кольцо кадров команд (cmd_pos_, cmd_head_, cmd_tail_) не трогается:
    // пишет его ISR, а кадр RESET poll() уже забрал.
    awaiting_ack_  = false;
    status_hidden_ = false;

    armed_code_   = kStNone;
    armed_len_    = 0;
    nak_streak_   = 0;
    short_streak_ = 0;

    readiness_         = Readiness::NotReady;
    sector_size_bytes_ = 0;
    file_length_       = 0;
    telemetry_flags_   = 0;

    data_pos_       = 0;
    awaiting_data_  = false;
    request_offset_ = 0;
    request_length_ = 0;
    received_       = false;

    has_queued_request_ = false;

    telemetry_dirty_  = 0;
    telemetry_cursor_ = 0;
    song_request_     = SongPick{};

    if (callbacks_.on_reset) callbacks_.on_reset(callbacks_.user);
}

// --- Физический уровень ---

SOUNDSINTH_HOT_PATH_ATTR("hp_on_command_byte")
void HostProtocol::on_command_byte(uint8_t byte) {
    // Саму ячейку статуса обнуляет платформа, одной записью. Это не
    // "команда закрыта": закрывает её только подтверждение (awaiting_ack_).
    //
    // Кольцо на два кадра: хост шлёт команды парами с паузой около 1.1 мс,
    // а Core1 бывает не зовёт poll() дольше. Решение о приёме - на первом
    // байте: при полном кольце кадр не пишется вовсе, иначе его байты легли
    // бы поверх ещё не разобранного.
    if (cmd_pos_ == 0) cmd_drop_ = static_cast<uint8_t>(cmd_head_ - cmd_tail_) >= 2u;
    if (!cmd_drop_) cmd_slots_[cmd_head_ & 1u][cmd_pos_] = byte;
    if (++cmd_pos_ >= kCommandBytes) {
        cmd_pos_ = 0;
        if (cmd_drop_) {
            ++cmd_overruns_;
        } else {
            std::atomic_signal_fence(std::memory_order_release);
            cmd_head_ = static_cast<uint8_t>(cmd_head_ + 1u);
        }
    }
}

SOUNDSINTH_HOT_PATH_ATTR("hp_on_data_byte")
void HostProtocol::on_data_byte(uint8_t byte) {
    // Проверка переполнения - здесь и безусловно: числом байт с шины
    // распоряжается хост, без проверки запись уходит за буфер. Отсечённое
    // считается (data_overflow).
    if (data_pos_ >= kDataBufferBytes) {
        ++cnt_.data_overflow;
        return;
    }
    data_buf_[data_pos_] = byte;
    ++data_pos_;
}

// --- Основной поток ---

SOUNDSINTH_HOT_PATH_ATTR("hp_poll")
void HostProtocol::poll() {
    // Снимок приёма команд хоста - до последней проверки кольца: байт,
    // пришедший после неё, покажет сверка после выставления.
    const uint8_t head0   = cmd_head_;
    const uint8_t pos0    = *const_cast<volatile uint8_t*>(&cmd_pos_);
    const uint32_t drops0 = *const_cast<volatile uint32_t*>(&cmd_overruns_);
    published_            = false;
    while (cmd_tail_ != cmd_head_) {
        std::atomic_signal_fence(std::memory_order_acquire);
        std::memcpy(cmd_, cmd_slots_[cmd_tail_ & 1u], kCommandBytes);
        cmd_tail_ = static_cast<uint8_t>(cmd_tail_ + 1u); // слот свободен до разбора
        dispatch_host_command();
    }
    // Спрятанная команда возвращается, когда кадр хоста, пришедший поверх
    // её выставления, разобран: кольцо пусто и новый кадр не начат. TRACE и
    // NAK возвращают её сами; START, например, - нет.
    if (status_hidden_ && cmd_tail_ == cmd_head_ && *const_cast<volatile uint8_t*>(&cmd_pos_) == 0) {
        status_hidden_ = false;
        if (awaiting_ack_ && !published_) rearm();
    }
    // Только при !awaiting_ack_: статус снят на первом байте команды хоста, а
    // разобрана она после восьмого; выставленное в эту щель получит чужое
    // подтверждение.
    if (awaiting_ack_) return;
    arm_next();
    // Байт команды хоста во время выставления: ISR снял статус раньше, чем
    // платформа выставила новый, и хост увидел бы команду до разбора своего
    // кадра (исполнил бы её дважды или отдал подтверждение не той). Статус
    // прячется до разбора кадра.
    std::atomic_signal_fence(std::memory_order_acquire);
    if (awaiting_ack_ &&
        (cmd_head_ != head0 || *const_cast<volatile uint8_t*>(&cmd_pos_) != pos0 || *const_cast<volatile uint32_t*>(&cmd_overruns_) != drops0)) {
        if (hide_fn_) hide_fn_(arm_user_);
        status_hidden_ = true;
    }
}

SOUNDSINTH_HOT_PATH_ATTR("hp_dispatch_host_command")
void HostProtocol::dispatch_host_command() {
    switch (cmd_[0]) {
        case kHcReset: {
            reset();
            uint8_t name[kBoardNameBytes];
            for (uint32_t i = 0; i < kBoardNameBytes - 1u; ++i) {
                name[i] = kBoardName.bytes[i];
            }
            name[kBoardNameBytes - 1u] = volume_;
            arm(kStResetDone, name, sizeof(name));
            return;
        }

        case kHcStart:
            start_session();
            return;

        case kHcDone:
            // Кадр конца трека дошёл: цепочка "трек доиграл - Ended доставлен -
            // сброс" читается по журналу.
            if (awaiting_ack_ && armed_code_ == kStPosition && (armed_args_[2] & kStateMask) == static_cast<uint8_t>(PlaybackState::Ended)) {
                push_debug_event(DebugEventKind::EndedDelivered, armed_args_[0], armed_args_[1], 0);
            }
            awaiting_ack_ = false;
            nak_streak_   = 0;
            handle_done();
            return;

        case kHcNak:
            ++cnt_.naks;
            push_debug_event(DebugEventKind::Nak, armed_code_, nak_streak_, awaiting_ack_ ? 1u : 0u);
            retry_armed();
            return;

        case kHcTransport:
            // Запрос ждёт сеанса в одной ячейке, следующий затирает прежний. Неизвестный
            // код отбрасывается: искажение на шине не должно ставить трек на паузу.
            if (cmd_[1] >= static_cast<uint8_t>(TransportOp::PauseToggle) && cmd_[1] <= static_cast<uint8_t>(TransportOp::SeekBackward)) {
                transport_request_ = static_cast<TransportOp>(cmd_[1]);
                push_debug_event(DebugEventKind::Transport, cmd_[1], 0, 0);
            } else if ((cmd_[1] & ~(kVolumeAutoBit | kVolumeStepMask)) == kVolumeOp && (cmd_[1] & kVolumeStepMask) != 0) {
                volume_request_ = cmd_[1];
            }
            // Как и TRACE: обмен не меняет, снятую команду вернуть.
            if (awaiting_ack_) rearm();
            return;

        case kHcSong:
            song_request_ = SongPick{get_u16(&cmd_[1]), get_u16(&cmd_[3]), cmd_[5]};
            if (awaiting_ack_) rearm();
            return;

        case kHcConfigExit:
            if (cmd_[1] >= static_cast<uint8_t>(ConfigExit::Discard) && cmd_[1] <= static_cast<uint8_t>(ConfigExit::Reenter)) {
                config_exit_request_ = static_cast<ConfigExit>(cmd_[1]);
            }
            if (awaiting_ack_) rearm();
            return;

        case kHcTrace: {
            const uint16_t a = get_u16(&cmd_[2]);
            const uint16_t b = get_u16(&cmd_[4]);
            push_debug_event(DebugEventKind::PluginTrace, cmd_[1], a, b);
            // TRACE обмен не меняет: снятую с шины неподтверждённую команду вернуть.
            if (awaiting_ack_) rearm();
            return;
        }

        default:
            // Неизвестная команда (искажённая на шине): её первый байт уже
            // снял статус, и неподтверждённую команду платы хост больше не
            // увидит. Вернуть, как по NAK, с тем же пределом попыток.
            // Счётчик - единственный признак сдвига кадра команд.
            ++cnt_.unknown;
            retry_armed();
            return;
    }
}

void HostProtocol::end_session() {
    readiness_          = Readiness::NotReady;
    awaiting_data_      = false;
    has_queued_request_ = false;
    telemetry_dirty_    = 0;
}

// Во флеше: только по NAK и неизвестной команде, на исправной связке - ни
// разу.
SOUNDSINTH_NOINLINE void HostProtocol::retry_armed() {
    // Уже подтверждённую команду не возвращать: poll() тут же выставил бы
    // поверх неё следующую, и подтверждение хоста за старую досталось бы
    // новой (окно с длиной 0 - короткое чтение, запрос потерян).
    if (!awaiting_ack_) return;
    ++nak_streak_;
    if (nak_streak_ < kMaxNak) {
        // Повтор окна ложится с начала: хост при сбое посреди окна (прямой
        // проброс с карты) шлёт NAK поверх уже отданных байт.
        if (awaiting_data_) data_pos_ = 0;
        rearm();
        return;
    }
    // Сдаться.
    ++cnt_.nak_giveups;
    nak_streak_   = 0;
    awaiting_ack_ = false; // кадр закрыт, хоть и без успеха
    push_debug_event(DebugEventKind::NakGiveup, armed_code_, 0, 0);
    // Позиция с Ended не теряется: только по ней хост уходит на следующий
    // файл, а повторного set_position с тем же значением не будет. Кадр
    // предлагается снова, пока хост его не заберёт или не сбросит сессию.
    if (armed_code_ == kStPosition && (armed_args_[2] & kStateMask) == static_cast<uint8_t>(PlaybackState::Ended)) {
        telemetry_dirty_ |= kTelemetryPosition;
    }
    if (awaiting_data_) {
        // Файловый запрос сдан: наверх уходит короткое чтение, и загрузка
        // проваливается заметно, а не висит в ожидании данных, которых не
        // будет.
        awaiting_data_ = false;
        received_len_  = 0;
        received_      = true;
    }
}

SOUNDSINTH_HOT_PATH_ATTR("hp_handle_done")
void HostProtocol::handle_done() {
    if (!awaiting_data_) {
        // Команда без данных: подтверждения достаточно.
        return;
    }
    awaiting_data_ = false;

    uint16_t written = get_u16(&cmd_[1]);

    // Длина пришла с шины и могла исказиться. Без отсечки испорченный
    // байт отправил бы чтение за буфер; больше окна хост не присылает.
    if (written > kDataBufferBytes) {
        ++cnt_.done_overflow;
        written = kDataBufferBytes;
    }

    // ISR насчитал меньше, чем хост подтвердил: байт окна потерян по дороге
    // (переполнение очереди записи), данные после него сдвинуты. Окно
    // просится снова, но не больше kMaxNak раз подряд, - потом короткое
    // чтение.
    uint16_t len = (written < request_length_) ? written : request_length_;
    if (data_pos_ < written) {
        ++cnt_.data_short;
        if (++short_streak_ < kMaxNak) {
            queued_offset_      = request_offset_;
            queued_length_      = request_length_;
            has_queued_request_ = true;
            return;
        }
        len = 0;
    }
    short_streak_ = 0;
    if (written < request_length_) ++cnt_.short_done;
    received_len_ = len;
    received_     = true;
}

SOUNDSINTH_HOT_PATH_ATTR("hp_take_received")
bool HostProtocol::take_received(uint16_t& length) {
    if (!received_) return false;
    received_ = false;
    length    = received_len_;
    return true;
}

// --- Выставление команды ---

// Одна копия на все места вызова: встроенная стоила бы SRAM.
SOUNDSINTH_NOINLINE SOUNDSINTH_HOT_PATH_ATTR("hp_arm")
void HostProtocol::arm(uint8_t code, const uint8_t* payload, uint8_t payload_len) {
    // Длиннее kMaxPayload - отсечь (иначе затрёт соседние поля) и посчитать
    // в arg_overflow.
    if (payload_len > kMaxPayload) {
        ++cnt_.arg_overflow;
        payload_len = kMaxPayload;
    }

    uint8_t sum = 0;
    for (uint8_t i = 0; i < payload_len; ++i) {
        armed_args_[i] = payload[i];
        sum            = static_cast<uint8_t>(sum + payload[i]);
    }
    armed_args_[payload_len] = sum; // контрольный байт последним
    armed_len_               = static_cast<uint8_t>(payload_len + 1);
    awaiting_ack_            = true; // закроет только подтверждение
    armed_code_              = code;
    nak_streak_              = 0;
    published_               = true;

    if (arm_fn_) arm_fn_(arm_user_, code, armed_args_, armed_len_);
}

SOUNDSINTH_HOT_PATH_ATTR("hp_rearm")
void HostProtocol::rearm() {
    // Через тот же arm_fn_, что и arm(), а не отдельным сбросом индекса на
    // платформе: кадр публикуется одним путём. Сумма уже в armed_args_.
    published_     = true;
    status_hidden_ = false;
    if (arm_fn_) arm_fn_(arm_user_, armed_code_, armed_args_, armed_len_);
}

SOUNDSINTH_HOT_PATH_ATTR("hp_start_session")
void HostProtocol::start_session() {
    const uint8_t sector_enum = cmd_[kStartSectorEnum];
    if (sector_enum >= kSectorEnumCount) {
        // Мусорный размер сектора (у команд хоста нет контрольного байта):
        // сессию не начинать, но сказать об этом.
        push_debug_event(DebugEventKind::SessionRejected, sector_enum, 0, 0);
        return;
    }
    sector_size_bytes_ = kSectorBytesMin << sector_enum;
    file_length_       = get_u32(&cmd_[kStartFileLength]);
    telemetry_flags_   = cmd_[kStartTelemetry];
    readiness_         = Readiness::NotReady;
    session_song_      = song_request_;
    song_request_      = SongPick{};
    // Позиция ставится сразу: пока идёт загрузка, хосту есть что показать.
    store_position(to_bcd8(0), to_bcd8(0), static_cast<uint8_t>(PlaybackState::Loading));
    rotate_session_counters();
    // Порядок загрузки - в старших битах: по нему видно, какой хост говорит
    // (плагин шлёт 0, Ugly Player 1).
    push_debug_event(DebugEventKind::SessionStart, telemetry_flags_,
                     static_cast<uint16_t>(sector_size_bytes_ | ((cmd_[kStartLoadOrder] & 0x0fu) << kSessionOrderShift)), file_length_);
    // Готова сессия только по mark_session_ready.
    if (callbacks_.on_session_start) {
        callbacks_.on_session_start(callbacks_.user, sector_size_bytes_, file_length_, telemetry_flags_, cmd_[kStartLoadOrder]);
    }
}

SOUNDSINTH_HOT_PATH_ATTR("hp_store_position")
void HostProtocol::store_position(uint8_t minutes_bcd, uint8_t seconds_bcd, uint8_t state) {
    position_[0]      = minutes_bcd;
    position_[1]      = seconds_bcd;
    position_[2]      = state;
    telemetry_dirty_ |= kTelemetryPosition;
}

SOUNDSINTH_HOT_PATH_ATTR("hp_arm_next")
void HostProtocol::arm_next() {
    // Порядок и есть приоритет: данные важнее телеметрии. Но после окна
    // данных - до kTelemetryPerWindow кадров телеметрии: догрузка идёт окнами
    // подряд, и без этого VU и спектр хоста стоят до её конца. Кадр
    // телеметрии - десятки байт против окна в kDataBufferBytes.
    if (has_queued_request_ && telemetry_credit_ != 0 && (telemetry_dirty_ & telemetry_flags_) != 0) {
        try_arm_telemetry();
        return;
    }
    if (has_queued_request_) {
        has_queued_request_ = false;
        telemetry_credit_   = kTelemetryPerWindow;

        uint8_t a[kReadArgBytes];
        put_u32(&a[kReadOffset], queued_offset_);
        put_u16(&a[kReadLength], queued_length_);
        put_u32(&a[kReadOffsetCopy], queued_offset_);
        put_u16(&a[kReadLengthCopy], queued_length_);

        request_offset_ = queued_offset_;
        request_length_ = queued_length_;
        data_pos_       = 0;
        awaiting_data_  = true;

        const bool fits = (file_length_ >= queued_offset_) && (file_length_ - queued_offset_ >= kDataBufferBytes);
        const bool fast = (sector_size_bytes_ != 0) && (queued_offset_ & (sector_size_bytes_ - 1u)) == 0 && (queued_length_ >= kFastReadMinBytes) && fits;
        arm(fast ? kStReadFast : kStReadSlow, a, sizeof(a));
        return;
    }

    if (readiness_ == Readiness::Ready) {
        readiness_ = Readiness::Announced;
        arm(kStSessionReady, nullptr, 0);
        return;
    }

    try_arm_telemetry();
}

// Коды заданы проводом; вид k обязан отвечать кодом kStFileInfo + k.
static_assert(HostProtocol::kStFileInfo + HostProtocol::kTelemetryPositionLsb == HostProtocol::kStPosition &&
                  HostProtocol::kStFileInfo + HostProtocol::kTelemetryVuLsb == HostProtocol::kStVu &&
                  HostProtocol::kStFileInfo + HostProtocol::kTelemetrySpectrumLsb == HostProtocol::kStSpectrum &&
                  HostProtocol::kStFileInfo + HostProtocol::kTelemetryPsramStatsLsb == HostProtocol::kStPsramStats &&
                  HostProtocol::kStFileInfo + HostProtocol::kTelemetryEngineLoadLsb == HostProtocol::kStEngineLoad &&
                  HostProtocol::kStFileInfo + HostProtocol::kTelemetryTrackMetaLsb == HostProtocol::kStTrackMeta,
              "the telemetry kind code is kStFileInfo plus the kind number");
static_assert(HostProtocol::kTelemetryKindCount <= HostProtocol::kTelemetryKindsMax &&
                  HostProtocol::kInternalBase >= HostProtocol::kStFileInfo + HostProtocol::kTelemetryKindsMax,
              "the telemetry codes stay below the internal codes");

SOUNDSINTH_HOT_PATH_ATTR("hp_try_arm_telemetry")
void HostProtocol::try_arm_telemetry() {
    // Зовётся на каждом витке цикла Core1: когда отправлять нечего, выход
    // сразу, без обхода.
    const uint8_t pending = telemetry_dirty_ & telemetry_flags_;
    if (pending == 0) return;
    if (telemetry_credit_ != 0) --telemetry_credit_;
    // Круговой обход от курсора: каждый вид телеметрии получает очередь, ни
    // один не вытеснит остальные, как бы часто ни обновлялся.
    auto next_kind = [](uint8_t k) { return k + 1u == kTelemetryKindCount ? uint8_t{0} : static_cast<uint8_t>(k + 1u); };
    uint8_t kind   = telemetry_cursor_;
    while ((pending & (1u << kind)) == 0) {
        kind = next_kind(kind);
    }
    telemetry_dirty_  = static_cast<uint8_t>(telemetry_dirty_ & ~(1u << kind));
    telemetry_cursor_ = next_kind(kind);
    // Буфер и длина - непосредственными значениями в коде: таблица легла бы
    // в .rodata во флеш, а функция - в SRAM.
    const uint8_t* payload = file_info_;
    uint8_t len            = sizeof(file_info_);
    switch (kind) {
        case kTelemetryPositionLsb:
            payload = position_;
            len     = sizeof(position_);
            break;
        case kTelemetryVuLsb:
            payload = vu_;
            len     = sizeof(vu_);
            break;
        case kTelemetrySpectrumLsb:
            payload = spectrum_;
            len     = sizeof(spectrum_);
            break;
        case kTelemetryPsramStatsLsb:
            payload = psram_;
            len     = sizeof(psram_);
            break;
        case kTelemetryEngineLoadLsb:
            payload = engine_load_;
            len     = sizeof(engine_load_);
            break;
        case kTelemetryTrackMetaLsb:
            arm_track_meta();
            return;
        default: // kTelemetryFileInfoLsb
            break;
    }
    arm(static_cast<uint8_t>(kStFileInfo + kind), payload, len);
}

// Во флеше: кадр метаданных - несколько раз на трек, а SRAM на счету.
SOUNDSINTH_NOINLINE void HostProtocol::arm_track_meta() {
    // 0x15 - вперёд метаданных: по нему хост стирает прежние.
    if ((telemetry_dirty_ & telemetry_flags_ & kTelemetryFileInfo) != 0) {
        telemetry_dirty_ = static_cast<uint8_t>((telemetry_dirty_ & ~kTelemetryFileInfo) | kTelemetryTrackMeta);
        arm(kStFileInfo, file_info_, sizeof(file_info_));
        return;
    }
    uint8_t frame[kTrackMetaBytes] = {};
    // Кадр, пока шли метаданные, сдан после kMaxNak попыток: остаток не
    // шлётся, хост без бита последнего кадра видит, что метаданные неполные.
    const bool gave_up = track_meta_frame_ != 0 && cnt_.nak_giveups != track_meta_giveups_;
    if (track_meta_fn_ == nullptr || gave_up || !track_meta_fn_(track_meta_user_, track_meta_frame_, frame)) {
        track_meta_fn_ = nullptr;
        return;
    }
    track_meta_giveups_ = cnt_.nak_giveups;
    if ((frame[0] & kTrackMetaLast) != 0) {
        track_meta_fn_ = nullptr;
    } else {
        ++track_meta_frame_;
        telemetry_dirty_ |= kTelemetryTrackMeta;
    }
    arm(kStTrackMeta, frame, sizeof(frame));
}

void HostProtocol::set_track_meta(TrackMetaFn fn, void* user) {
    track_meta_fn_    = fn;
    track_meta_user_  = user;
    track_meta_frame_ = 0;
    telemetry_dirty_  = static_cast<uint8_t>(fn != nullptr ? telemetry_dirty_ | kTelemetryTrackMeta : telemetry_dirty_ & ~kTelemetryTrackMeta);
}

// --- Управление извне ---

SOUNDSINTH_HOT_PATH_ATTR("hp_request_file_chunk")
void HostProtocol::request_file_chunk(uint32_t offset, uint16_t length) {
    received_           = false; // окно прошлого запроса больше не отдаётся
    has_queued_request_ = true;
    queued_offset_      = offset;
    queued_length_      = length;
}

// Раз на сессию, зовут из флеша.
void HostProtocol::mark_session_ready() {
    readiness_ = Readiness::Ready;
    push_debug_event(DebugEventKind::SessionReady, 0, 0, 0);
}

HostProtocol::StateSnapshot HostProtocol::state_snapshot() const {
    StateSnapshot s;
    s.armed_code       = armed_code_;
    s.awaiting_ack     = awaiting_ack_;
    s.readiness        = static_cast<uint8_t>(readiness_);
    s.queued_request   = has_queued_request_;
    s.awaiting_data    = awaiting_data_;
    s.telemetry_dirty  = telemetry_dirty_;
    s.data_pos         = data_pos_;
    s.cmd_overruns     = cmd_overruns_;
    s.unknown_commands = cnt_.unknown;
    s.data_short       = cnt_.data_short;
    s.short_done       = cnt_.short_done;
    return s;
}

void HostProtocol::set_file_info(uint8_t minutes, uint8_t seconds, uint16_t num_samples, uint16_t num_patterns, uint16_t num_instruments) {
    // Неизвестное время идёт как есть: 0xFF - не BCD ни в одной тетраде, с
    // настоящим значением не спутать.
    const bool unknown = minutes == kTimeUnknown;
    file_info_[0]      = unknown ? kTimeUnknown : to_bcd8(minutes);
    file_info_[1]      = unknown ? kTimeUnknown : to_bcd8(seconds);
    put_u16(&file_info_[2], num_samples);
    put_u16(&file_info_[4], num_patterns);
    put_u16(&file_info_[6], num_instruments);
    // Без сравнения: reset() значения не стирает, и второй трек с той же
    // длительностью и счётчиками остался бы без file_info.
    telemetry_dirty_ |= kTelemetryFileInfo;
    // Новый трек: недосланные метаданные прошлого бросаются.
    set_track_meta(nullptr, nullptr);
}

void HostProtocol::set_position(uint8_t minutes, uint8_t seconds, PlaybackState state, uint8_t flags) {
    const uint8_t m  = to_bcd8(minutes);
    const uint8_t s  = to_bcd8(seconds);
    const uint8_t st = static_cast<uint8_t>((static_cast<uint8_t>(state) & kStateMask) | flags);
    if (position_[0] == m && position_[1] == s && position_[2] == st) return;
    store_position(m, s, st);
}

// В SRAM: цикл Core1 зовёт на каждом обороте, из флеша строка вытесняла бы из
// кэша XIP код звука.
SOUNDSINTH_HOT_PATH_ATTR("take_transport")
TransportOp HostProtocol::take_transport_request() {
    const TransportOp op = transport_request_;
    transport_request_   = TransportOp::None;
    return op;
}

ConfigExit HostProtocol::take_config_exit() {
    const ConfigExit op  = config_exit_request_;
    config_exit_request_ = ConfigExit::None;
    return op;
}

void HostProtocol::update_kind(uint8_t* dst, const uint8_t* next, uint8_t n, uint8_t bit) {
    if (std::memcmp(dst, next, n) == 0) return;
    std::memcpy(dst, next, n);
    telemetry_dirty_ |= bit;
}

void HostProtocol::set_vu(uint8_t left, uint8_t right) {
    const uint8_t next[] = {left, right};
    update_kind(vu_, next, sizeof(vu_), kTelemetryVu);
}

void HostProtocol::set_spectrum(const uint8_t bands16[16]) {
    update_kind(spectrum_, bands16, sizeof(spectrum_), kTelemetrySpectrum);
}

void HostProtocol::set_psram_stats(uint16_t total_samples, uint16_t queued, uint16_t loaded) {
    uint8_t next[6];
    put_u16(&next[0], total_samples);
    put_u16(&next[2], queued);
    put_u16(&next[4], loaded);
    update_kind(psram_, next, sizeof(psram_), kTelemetryPsramStats);
    // Трек без сэмплов шлёт кадр и при прежних нулях: без кадра хост держит
    // строку загрузки.
    if (total_samples == 0) telemetry_dirty_ |= kTelemetryPsramStats;
}

void HostProtocol::set_engine_load(uint8_t typical_voices, uint8_t peak_voices, uint8_t cpu_percent, uint8_t cull_level) {
    const uint8_t next[] = {typical_voices, peak_voices, cpu_percent, cull_level};
    update_kind(engine_load_, next, sizeof(engine_load_), kTelemetryEngineLoad);
}

// --- Диагностика ---

// Во флеше: раз на сессию, а копии счётчиков в start_session раздували
// бы SRAM.
SOUNDSINTH_NOINLINE void HostProtocol::rotate_session_counters() {
    prev_session_ = session_counters();
    session_base_ = cnt_;
}

HostProtocol::Counters HostProtocol::session_counters() const {
    const Counters& b = session_base_;
    Counters d;
    d.naks          = cnt_.naks - b.naks;
    d.nak_giveups   = cnt_.nak_giveups - b.nak_giveups;
    d.data_overflow = cnt_.data_overflow - b.data_overflow;
    d.done_overflow = cnt_.done_overflow - b.done_overflow;
    d.arg_overflow  = cnt_.arg_overflow - b.arg_overflow;
    d.events_lost   = cnt_.events_lost - b.events_lost;
    d.unknown       = cnt_.unknown - b.unknown;
    d.data_short    = cnt_.data_short - b.data_short;
    d.short_done    = cnt_.short_done - b.short_done;
    return d;
}

// Во флеше и не встраивается: события журнала - единицы за сессию, копии
// раздували бы код.
SOUNDSINTH_NOINLINE void HostProtocol::push_debug_event(DebugEventKind kind, uint8_t arg0, uint16_t arg1, uint32_t arg2) {
    const uint8_t head = debug_head_;
    const uint8_t next = static_cast<uint8_t>(head + 1);
    if (static_cast<uint8_t>(next - debug_tail_) > kDebugEventCapacity) {
        ++cnt_.events_lost; // переполнение: новое событие теряется
        return;
    }
    debug_events_[head % kDebugEventCapacity] = DebugEvent{kind, arg0, arg1, arg2};
    debug_head_                               = next;
}

bool HostProtocol::try_pop_debug_event(DebugEvent& out) {
    if (debug_tail_ == debug_head_) return false;
    out         = debug_events_[debug_tail_ % kDebugEventCapacity];
    debug_tail_ = static_cast<uint8_t>(debug_tail_ + 1);
    return true;
}

} // namespace machine::protocol
