// SPDX-License-Identifier: MIT
#include "machine/config/config.h"

#include <cstring>

#include "machine/config/config_fields.h"

namespace machine::config {
namespace {

// Значение за концом перечисления: его писала прошивка новее.
template <class E>
bool unknown(uint8_t v) {
    return v >= static_cast<uint8_t>(E::Count);
}

// Незнакомая роль - лучше никакая: чужой модификатор, вставший в CAPS
// SHIFT, ломает набор молча.
void clamp_mod(uint8_t& v) {
    if (unknown<ModRole>(v)) v = static_cast<uint8_t>(ModRole::None);
}

// Строка обрывается на первом непечатном знаке и всегда кончается нулём.
template <uint32_t N>
void clamp_text(char (&t)[N]) {
    uint32_t i = 0;
    while (i < N - 1u && ascii_printable(static_cast<uint8_t>(t[i]))) {
        ++i;
    }
    std::memset(t + i, 0, N - i);
}

} // namespace

void settings_preset(Settings& s, Preset p) {
    const Settings d;
    s.disksys         = d.disksys;
    s.divmmc_card1    = d.divmmc_card1;
    s.divmmc_card2    = d.divmmc_card2;
    s.zcontroller     = d.zcontroller;
    s.rom             = d.rom;
    s.reset_signal    = d.reset_signal;
    s.keyboard_layout = d.keyboard_layout;
    s.usb_mouse       = d.usb_mouse;
    s.usb_gamepad     = d.usb_gamepad;
    s.wifi            = d.wifi;
    s.gs              = d.gs;
    s.ay_emulation    = d.ay_emulation;
    s.saa1099         = d.saa1099;
    s.dac             = d.dac;
    if (p == Preset::MusicaOnly) return;
    s.disksys         = static_cast<uint8_t>(p == Preset::DivMmc ? DiskSys::DivMmc : DiskSys::TrDos);
    s.reset_signal    = 1;
    s.keyboard_layout = static_cast<uint8_t>(Layout::Picard);
    s.usb_mouse       = 1;
    s.usb_gamepad     = 1;
    settings_clamp(s);
}

void settings_clamp(Settings& s) {
    // Флаги и числа - в пределы таблицы ключей, перечисления - значение не
    // из таблицы имён становится умолчанием: новый ключ приводится сам.
    // Модификаторы и раскладка - ниже: у них запасное значение своё.
    for (const KeyDesc& k : kKeys) {
        uint8_t& v = s.*k.field;
        if (k.kind == Kind::Flag || k.kind == Kind::Number) {
            if (v < k.min) v = k.min;
            if (v > k.max) v = k.max;
            continue;
        }
        if (k.kind == Kind::Mod || k.kind == Kind::Layout) continue;
        const NameTable t = names_of(k.kind);
        bool named        = t.items == nullptr;
        for (uint32_t i = 0; i < t.count && !named; ++i) {
            named = t.items[i].value == v;
        }
        if (!named) v = kSettingsDefaults.*k.field;
    }
    clamp_text(s.wifi_ssid);
    clamp_text(s.wifi_pass);

    // Запасные значения перечислений - умолчания, и они безопасны: дисковой
    // системы нет (чужая отдала бы машине память или ПЗУ не тем способом),
    // ПЗУ машины (чужой образ машину не запустит), носителей нет (отвечать
    // машине с чужого носителя хуже, чем молчать).
    static_assert(kSettingsDefaults.disksys == static_cast<uint8_t>(DiskSys::None), "an unknown disk system falls back to none");
    static_assert(kSettingsDefaults.rom == static_cast<uint8_t>(RomSource::Board), "an unknown ROM source falls back to the machine ROM");
    static_assert(kSettingsDefaults.divmmc_card1 == static_cast<uint8_t>(Media::None), "an unknown medium falls back to none");

    // Частота и задержка PSRAM - не в таблице ключей файла.
    if (s.psram_clock >= kPsramClockCount) s.psram_clock = kPsramClockDefault;
    if (s.psram_rxdelay > kPsramRxMax) s.psram_rxdelay = kPsramRxDefault;

    clamp_mod(s.mod_right_shift);
    clamp_mod(s.mod_left_ctrl);
    clamp_mod(s.mod_right_ctrl);
    clamp_mod(s.mod_left_alt);
    clamp_mod(s.mod_right_alt);

    // Незнакомая раскладка - не выключение клавиатуры, а наша: выключать
    // её из-за чужого номера пользователь не просил.
    if (unknown<Layout>(s.keyboard_layout)) {
        s.keyboard_layout = static_cast<uint8_t>(Layout::Picard);
    }

    // Esc и забой заняты отменой, коды ниже 4 - не клавиши, выше kKeyCodeMax -
    // не клавиши раскладки.
    for (auto& action : s.joy_keys) {
        for (uint8_t& code : action) {
            if (code == kKeyEsc || code == kKeyBackspace || code < kKeyCodeMin || code > kKeyCodeMax) code = 0;
        }
    }

    // DivMMC грузит машину со своей карты, а для этого обязан её сбросить:
    // без сброса машина уже стоит в чужом ПЗУ, и подставлять ей память
    // поздно.
    if (divmmc_selected(s)) s.reset_signal = 1;
    // DivMMC грузится с карты: без неё машине грузиться не с чего.
    if (divmmc_selected(s) && !device_on(s.divmmc_card1) && !device_on(s.divmmc_card2)) s.divmmc_card1 = static_cast<uint8_t>(Media::Sd);
}

} // namespace machine::config
