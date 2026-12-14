// SPDX-License-Identifier: MIT
// Сборка без MIDI (SOUNDSINTH_WITH_MIDI=0): живого режима нет,
// записи в порт A AY не разбираются, движок живой песни не собирается.

#include "player/live/live_session.h"

namespace player::live {

void set_input(const LiveInput&) {}
bool session_active() {
    return false;
}
const soundsinth::model::PatternCell* live_row(void*) {
    return nullptr;
}
bool session_begin(uint32_t) {
    return false;
}
void session_end() {}
void session_reset() {}
void scan_stream_before_session(uint32_t) {}
bool stream_detected() {
    return false;
}
void track_memory_request() {}
bool track_memory_requested() {
    return false;
}
void track_memory_grant() {}
bool track_memory_granted() {
    return false;
}
uint32_t silent_ms(uint32_t) {
    return 0;
}
void feed_stream_before_session(uint32_t) {}
bool serve_requests() {
    return false;
}
void session_log_stats() {}
void ay_tap_log_stats() {}
void note_missing(const soundsinth::engine::TrackerEngine&) {}
void* row_user() {
    return nullptr;
}

} // namespace player::live
