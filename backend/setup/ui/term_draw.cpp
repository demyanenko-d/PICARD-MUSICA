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
    p.attr = kAttrDialog;
    p.at(x, y);
    p.putc(kChTl);
    p.repeat(kChH, w - 2u);
    p.putc(kChTr);
    p.at(x, y + 1u);
    p.putc(kChV);
    const uint32_t len  = len_of(title);
    const uint32_t room = w - 2u > len ? w - 2u - len : 0u;
    p.spaces(room / 2u);
    p.puts_max(title, w - 2u);
    p.spaces(room - room / 2u);
    p.putc(kChV);
    p.at(x, y + 2u);
    p.putc(kChVl);
    p.repeat(kChH1, w - 2u);
    p.putc(kChVr);
    uint32_t r = y + kDlgBody;
    for (; r < y + h - 1u; ++r) {
        p.at(x, r);
        p.putc(kChV);
        p.spaces(w - 2u);
        p.putc(kChV);
    }
    p.at(x, r);
    p.putc(kChBl);
    p.repeat(kChH, w - 2u);
    p.putc(kChBr);
}

void footer(Pen& p, const char* s) {
    p.attr = kAttrNormal;
    p.at(0, kRowFoot);
    p.puts_pad(s, kTermCols);
}

uint32_t wrap_len(const char* s, uint32_t width) {
    uint32_t len = 0;
    uint32_t cut = 0;
    while (s[len] != 0 && s[len] != '\n' && len < width) {
        if (s[len] == ' ') cut = len;
        ++len;
    }
    // Слово, что кончилось ровно на краю, остаётся в строке.
    if (len == width && s[len] != 0 && s[len] != '\n' && s[len] != ' ' && cut != 0) len = cut;
    return len;
}

} // namespace setup::ui