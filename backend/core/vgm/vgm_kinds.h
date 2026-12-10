// SPDX-License-Identifier: MIT
#pragma once

// Внутреннее плеера VGM: общее для журнала (-O3) и заголовка и заведения
// чипов (-Os).

#include <type_traits>

#include "core/vgm/vgm.h"
#include "core/vgm/vgm_fm.h"
#include "core/vgm/vgm_opn.h"
#include "core/vgm/vgm_pcm.h"
#include "core/vgm/vgm_psg.h"
#include "core/vgm/vgm_wave.h"

namespace soundsinth::vgm {

inline size_t up8(size_t n) {
    return (n + 7u) & ~size_t{7};
}

// Длина команды журнала вместе с кодом; 0 - команда неизвестна или обрезана.
// Коды 0x00-0x2F не заняты, VGMPlay пропускает их по байту; неизвестные
// 0x60-0x9F обрывают журнал и у него.
uint32_t command_bytes(const uint8_t* p, uint32_t left, uint32_t version);

// Команда журнала адресована этому чипу: cmd - её код, a и b - первые байты.
bool addressed(const ChipSpec& s, uint8_t cmd, uint8_t a, uint8_t b);

// Чип вида kind по адресу p - в f указателем на свою структуру. Вид чипа
// становится типом только здесь.
template <class P, class F>
auto visit(Chip kind, P* p, F&& f) {
    switch (kind) {
        case Chip::Sn76489:
            break;
        case Chip::Ay8910:
            return f(static_cast<Ay*>(p));
        case Chip::Saa1099:
            return f(static_cast<Saa*>(p));
        case Chip::Scc:
            return f(static_cast<Scc*>(p));
        case Chip::Ym2203:
            return f(static_cast<Opn*>(p));
        case Chip::Ym2610:
        case Chip::Ym2608:
            return f(static_cast<Opnb*>(p));
        case Chip::Ym2612:
            return f(static_cast<Opn2*>(p));
        case Chip::Ym2413:
            return f(static_cast<Opll*>(p));
        case Chip::Ym2151:
            return f(static_cast<Opm2151*>(p));
        case Chip::Opl2:
        case Chip::Opl3:
            return f(static_cast<Opl*>(p));
        case Chip::Y8950:
            return f(static_cast<Y8950*>(p));
        case Chip::NesApu:
            return f(static_cast<Nes*>(p));
        case Chip::Huc6280:
            return f(static_cast<Huc*>(p));
        case Chip::Dmg:
            return f(static_cast<Dmg*>(p));
        case Chip::Okim6295:
            return f(static_cast<Oki*>(p));
        case Chip::Okim6258:
            return f(static_cast<Oki6258*>(p));
        case Chip::K054539:
            return f(static_cast<K539*>(p));
        case Chip::C140:
            return f(static_cast<Namco140*>(p));
        case Chip::X1010:
            return f(static_cast<Seta*>(p));
        case Chip::Ga20:
            return f(static_cast<Irem*>(p));
        case Chip::K053260:
            return f(static_cast<K260*>(p));
        case Chip::Vsu:
            return f(static_cast<VirtualBoy*>(p));
        case Chip::WonderSwan:
            return f(static_cast<Wonder*>(p));
        case Chip::Rf5c68:
            return f(static_cast<Ricoh68*>(p));
        case Chip::Rf5c164:
            return f(static_cast<Ricoh164*>(p));
        case Chip::SegaPcm:
            return f(static_cast<SegaPcmUnit*>(p));
        case Chip::C352:
            return f(static_cast<Namco352*>(p));
        case Chip::MultiPcm:
            return f(static_cast<SegaMulti*>(p));
        case Chip::Ymz280b:
            return f(static_cast<Pcmd8*>(p));
        case Chip::Pokey:
            return f(static_cast<Atari*>(p));
        case Chip::Beeper:
            return f(static_cast<Beep*>(p));
        case Chip::SteDma:
            return f(static_cast<SteDma*>(p));
        case Chip::PokeyHw:
            return f(static_cast<AtariHw*>(p));
    }
    return f(static_cast<Sn*>(p));
}
template <class F>
auto visit(Unit& u, F&& f) {
    return visit(u.spec.kind, &u, f);
}

// Конец батча и число звучащих каналов вида: свои end и heard, если вид
// их объявил, иначе run_to до конца батча и chip.heard().
template <class C, class = void>
struct OwnEnd : std::false_type {};
template <class C>
struct OwnEnd<C, std::void_t<decltype(&C::end)>> : std::true_type {};
template <class C, class = void>
struct OwnHeard : std::false_type {};
template <class C>
struct OwnHeard<C, std::void_t<decltype(&C::heard)>> : std::true_type {};

template <class C>
void unit_end(C& c, uint32_t n) {
    if constexpr (OwnEnd<C>::value) {
        c.end(n);
    } else {
        run_to(c, n);
    }
}
template <class C>
uint32_t unit_heard(const C& c) {
    if constexpr (OwnHeard<C>::value) {
        return c.heard();
    } else {
        return c.chip.heard();
    }
}

} // namespace soundsinth::vgm
