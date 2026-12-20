// SPDX-License-Identifier: MIT
#include "core/midi/ay_midi.h"

namespace soundsinth::midi {

bool MidiParser::feed(uint8_t byte, MidiEvent& out) {
    sysex_ready_ = false;                // готовность - только на байте F7
    if (byte >= kRealTime) return false; // реальное время - в любом месте потока

    if (byte & kStatusBit) {
        if (byte == kSysex) {
            in_sysex_  = true;
            sysex_len_ = 0;
            status_    = 0;
            return false;
        }
        if (byte >= kSysex) {
            // Конец SysEx и системные общие: running status сбрасывается,
            // их данные пропускаются как байты без статуса. Оборванное
            // сообщение (новый статус вместо F7) не отдаём.
            sysex_ready_ = in_sysex_ && byte == kSysexEnd;
            in_sysex_    = false;
            status_      = 0;
            return false;
        }
        in_sysex_ = false;
        status_   = byte;
        have_     = 0;
        return false;
    }

    if (in_sysex_) {
        if (sysex_len_ < kSysexKeep) sysex_[sysex_len_] = byte;
        ++sysex_len_;
        return false;
    }
    if (status_ == 0) {
        ++skipped_;
        return false;
    }
    data_[have_++] = byte;
    if (have_ < channel_data_bytes(status_)) return false;
    have_ = 0; // running status: следующие данные - то же сообщение

    out.status = status_;
    out.d1     = data_[0];
    out.d2     = channel_data_bytes(status_) == 2u ? data_[1] : 0;
    return true;
}

} // namespace soundsinth::midi
