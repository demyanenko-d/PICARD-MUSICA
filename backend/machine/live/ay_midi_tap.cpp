// SPDX-License-Identifier: MIT
#include "machine/live/ay_midi_tap.h"

#include <cinttypes>
#include <cstring>

#include "platform/hot_path.h"
#include "platform/log.h"

#include "core/midi/ay_midi.h"

#include "machine/live/live_tap.h"

namespace machine::live {

namespace {

struct AyTap {
    TapReader tap; // свой хвост в кольце отвода
    soundsinth::midi::AyMidiInput input;
    uint32_t peak = 0; // записей AY за один разбор - запас кольца отвода
};

AyTap s_ay;

// Отвод AY -> сообщения. Возвращает, сколько сообщений разобрано; SysEx
// тоже считается - режим по нему и узнают, плееры начинают со сброса GM или
// GS. sink nullptr - выбросить.
// В SRAM: зовётся на каждом тике движка, а выборки команд из флеша шли бы
// тем же QMI, которым Core0 читает сэмплы из PSRAM.
uint32_t SOUNDSINTH_HOT_PATH(ay_drain)(void*, const player::live::LiveSink* sink) {
    uint32_t got = 0, writes = 0;
    uint32_t e = 0;
    soundsinth::midi::MidiEvent ev{};
    while (tap_pop(s_ay.tap, e)) {
        const TapPort port = tap_port(e);
        if (port != TapPort::AySelect && port != TapPort::AyData) continue;
        ++writes;
        const uint16_t write = static_cast<uint16_t>((port == TapPort::AySelect ? soundsinth::midi::kAyWriteSelect : 0u) | tap_data(e));
        const bool message   = s_ay.input.feed(write, ev);
        if (s_ay.input.sysex_ready()) {
            ++got;
            if (sink != nullptr) sink->sysex(sink->user, s_ay.input.sysex(), s_ay.input.sysex_len());
        }
        if (!message) continue;
        ++got;
        if (sink == nullptr) continue;
        uint8_t status = 0, d1 = 0, d2 = 0;
        soundsinth::midi::midi_event_bytes(ev, status, d1, d2);
        sink->event(sink->user, status, d1, d2);
    }
    // Сколько записей накопилось между разборами: запас кольца отвода видно
    // только отсюда, а считать их у писателя нельзя - это обработчик шины.
    if (writes > s_ay.peak) s_ay.peak = writes;
    return got;
}

void ay_reset(void*) {
    s_ay.input.reset();
}

void ay_begin(void*) {
    s_ay.peak = 0;
}

// Режим выключен: отличает плеера, который шлёт MIDI не в AY, от разбора,
// который не признал поток (у Z-Player устройство вывода выбирается
// настройкой, кроме порта A там есть SC-RS232 и UART ShamaZX). Строка -
// только когда что-то изменилось. Сеанс идёт: запас кольца и разбор.
void ay_log(void*, bool active, uint32_t events) {
    if (active) {
        debug_logf("live: AY tap - peak per drain %" PRIu32 " writes of %u, lost %" PRIu32 "; bytes %" PRIu32 ", framing errors %" PRIu32 ", skipped %" PRIu32
                   "\n",
                   s_ay.peak, static_cast<unsigned>(kTapRing), s_ay.tap.lost, s_ay.input.bytes(), s_ay.input.framing_errors(), s_ay.input.skipped_bytes());
        return;
    }
    // ~0u в s_last - заведомо не совпадающее значение: первый вызов печатает
    // всегда. Записи в порты AY, потери кольца, собранные байты, сбои кадра,
    // пропущенные разборщиком байты и готовые сообщения: по ним видно, на
    // какой ступени рвётся путь от записей в порт до нот.
    constexpr uint32_t kStats      = 6;
    static uint32_t s_last[kStats] = {~0u, 0, 0, 0, 0, 0};
    const uint32_t now[kStats]     = {tap_seen(), s_ay.tap.lost, s_ay.input.bytes(), s_ay.input.framing_errors(), s_ay.input.skipped_bytes(), events};
    if (std::memcmp(now, s_last, sizeof(now)) == 0) return;
    std::memcpy(s_last, now, sizeof(now));
    debug_logf("live: AY writes %" PRIu32 " lost %" PRIu32 " | bytes %" PRIu32 ", framing errors %" PRIu32 ", skipped %" PRIu32 ", events %" PRIu32
               " - mode off\n",
               now[0], now[1], now[2], now[3], now[4], now[5]);
}

const player::live::LiveInput kAyTap = {nullptr, &ay_drain, &ay_reset, &ay_begin, &ay_log};

} // namespace

const player::live::LiveInput& ay_tap_input() {
    return kAyTap;
}

} // namespace machine::live
