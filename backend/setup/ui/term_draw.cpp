// SPDX-License-Identifier: MIT
#include "setup/ui/term_draw.h"

namespace setup::ui {

void frame_row(Pen& p, uint32_t y, uint8_t l, uint8_t r, uint8_t fill) {
    p.at(0, y);
    p.putc(l);
    p.repeat(fill, kInner);
    p.putc(r);
}

void Box::draw(Pen& p, const char* title) const {
    p.attr = A_DLG;
    p.at(x, y);
    p.putc(CH_TL);
    p.repeat(CH_H, w - 2u);
    p.putc(CH_TR);
    p.at(x, y + 1u);
    p.putc(CH_V);
    const uint32_t len  = len_of(title);
    const uint32_t room = w - 2u > len ? w - 2u - len : 0u;
    p.spaces(room / 2u);
    p.puts_max(title, w - 2u);
    p.spaces(room - room / 2u);
    p.putc(CH_V);
    p.at(x, y + 2u);
    p.putc(CH_VL);
    p.repeat(CH_H1, w - 2u);
    p.putc(CH_VR);
    uint32_t r = y + DLG_BODY;
    for (; r < y + h - 1u; ++r) {
        p.at(x, r);
        p.putc(CH_V);
        p.spaces(w - 2u);
        p.putc(CH_V);
    }
    p.at(x, r);
    p.putc(CH_BL);
    p.repeat(CH_H, w - 2u);
    p.putc(CH_BR);
}

void footer(Pen& p, const char* s) {
    p.attr = A_N;
    p.at(0, kRowFoot);
    p.puts_pad(s, 32);
}

} // namespace setup::ui