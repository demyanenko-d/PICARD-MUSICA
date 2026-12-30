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
            return f(static_cast<Ay8910Unit*>(p));
        case Chip::Saa1099:
            return f(static_cast<Saa1099Unit*>(p));
        case Chip::Scc:
            return f(static_cast<SccUnit*>(p));
        case Chip::Ym2203:
            return f(static_cast<Ym2203Unit*>(p));
        case Chip::Ym2610:
        case Chip::Ym2608:
            return f(static_cast<Ym2610Unit*>(p));
        case Chip::Ym2612:
            return f(static_cast<Ym2612Unit*>(p));
        case Chip::Ym2413:
            return f(static_cast<Ym2413Unit*>(p));
        case Chip::Ym2151:
            return f(static_cast<Ym2151Unit*>(p));
        case Chip::Opl2:
        case Chip::Opl3:
            return f(static_cast<Opl3Unit*>(p));
        case Chip::Y8950:
            return f(static_cast<Y8950Unit*>(p));
        case Chip::NesApu:
            return f(static_cast<NesApuUnit*>(p));
        case Chip::Huc6280:
            return f(static_cast<Huc6280Unit*>(p));
        case Chip::Dmg:
            return f(static_cast<DmgUnit*>(p));
        case Chip::Okim6295:
            return f(static_cast<Okim6295Unit*>(p));
        case Chip::Okim6258:
            return f(static_cast<Okim6258Unit*>(p));
        case Chip::K054539:
            return f(static_cast<K054539Unit*>(p));
        case Chip::C140:
            return f(static_cast<C140Unit*>(p));
        case Chip::X1010:
            return f(static_cast<X1010Unit*>(p));
        case Chip::Ga20:
            return f(static_cast<Ga20Unit*>(p));
        case Chip::K053260:
            return f(static_cast<K053260Unit*>(p));
        case Chip::Vsu:
            return f(static_cast<VsuUnit*>(p));
        case Chip::WonderSwan:
            return f(static_cast<WonderSwanUnit*>(p));
        case Chip::Rf5c68:
            return f(static_cast<Rf5c68Unit*>(p));
        case Chip::Rf5c164:
            return f(static_cast<Rf5c164Unit*>(p));
        case Chip::SegaPcm:
            return f(static_cast<SegaPcmUnit*>(p));
        case Chip::C352:
            return f(static_cast<C352Unit*>(p));
        case Chip::MultiPcm:
            return f(static_cast<MultiPcmUnit*>(p));
        case Chip::Ymz280b:
            return f(static_cast<Ymz280bUnit*>(p));
        case Chip::Pokey:
            return f(static_cast<PokeyUnit*>(p));
        case Chip::Beeper:
            return f(static_cast<BeeperUnit*>(p));
        case Chip::SteDma:
            return f(static_cast<SteDmaUnit*>(p));
        case Chip::PokeyHw:
            return f(static_cast<PokeyHwUnit*>(p));
        case Chip::NesCart:
            return f(static_cast<NesCartUnit*>(p));
        case Chip::Sid:
            return f(static_cast<SidUnit*>(p));
    }
    return f(static_cast<Sn76489Unit*>(p));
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

// Память узла вида: своя bytes(spec), если она зависит от файла.
template <class C, class = void>
struct OwnBytes : std::false_type {};
template <class C>
struct OwnBytes<C, std::void_t<decltype(&C::bytes)>> : std::true_type {};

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
