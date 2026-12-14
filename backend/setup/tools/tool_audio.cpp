// SPDX-License-Identifier: MIT
#include "setup/tools/tool_audio.h"

namespace setup::tools {

using namespace ui;
using player::audio::kToneChannelModes;
using player::audio::kToneFreqs;
using player::audio::kToneLevels;
using player::audio::kToneSignals;
using player::audio::test_tone_set;
using player::audio::ToneParams;

void AudioTool::open(ToolScreen& scr) {
    view_ = AudioView{};
    tool_render_audio(scr, view_);
}

void AudioTool::stop() {
    view_.on = false;
    player::audio::test_tone_set(false, view_.p);
}

void AudioTool::key(ToolScreen& scr, uint8_t k) {
    if (k == kToolKeyEsc) return;
    AudioView& a  = view_;
    ToneParams& p = a.p;
    const int d   = k == kToolKeyRight ? 1 : (k == kToolKeyLeft ? -1 : 0);
    if (k == kToolKeyUp) a.row = value_step(a.row, -1, kAudioRows, false);
    if (k == kToolKeyDown) a.row = value_step(a.row, 1, kAudioRows, false);
    if (k == kToolKeyEnter) a.on = !a.on;
    if (d != 0) {
        switch (a.row) {
            case kAudioSignal:
                p.signal = value_step(p.signal, d, kToneSignals, true);
                break;
            case kAudioFreq:
                p.freq = value_step(p.freq, d, kToneFreqs, false);
                break;
            case kAudioLevel:
                p.level = value_step(p.level, -d, kToneLevels, false); // вправо - громче
                break;
            default:
                p.channels = value_step(p.channels, d, kToneChannelModes, true);
                break;
        }
    }
    test_tone_set(a.on, p);
    tool_render_audio(scr, a);
    scr.publish();
}

} // namespace setup::tools