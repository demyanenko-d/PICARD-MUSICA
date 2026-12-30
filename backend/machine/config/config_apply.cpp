// SPDX-License-Identifier: MIT
#include "machine/config/config_apply.h"

#include <cstddef>

#include "platform/boot_mode.h"
#include "platform/usb_host.h"

#include "core/vgm/vgm.h"

#include "devices/hid/joystick.h"
#include "devices/hid/mouse.h"
#include "devices/hid/pad_profile.h"
#include "devices/hid/usb_map.h"
#include "devices/sd/card_protocol.h"
#include "devices/sd/spi_emu.h"
#include "devices/storage/storage.h"

#include "player/settings.h"
#include "player/status.h"

#include "machine/config/config_service.h"
#include "machine/config/config_store.h"
#include "machine/config/rom_areas.h"

namespace machine::config {

namespace hal     = devices::hal;
namespace hid     = devices::hid;
namespace sd      = devices::sd;
namespace storage = devices::storage;

// Запись геймпадов в странице настроек - PadStore байт в байт.
static_assert(machine::config::kPadStoreEntries == hid::kPadEntries && machine::config::kPadStoreProfiles == hid::kPadProfiles,
              "the pad record layout follows the pad store");
static_assert(machine::config::kPadStoreBytes == sizeof(hid::PadStore), "the pad record holds the pad store");
static_assert(machine::config::kPadEntriesBytes == sizeof(hid::PadEntry) * hid::kPadEntries, "the old pad record holds the entries");
static_assert(machine::config::kPadSystemBytes == offsetof(hid::PadStore, modifier), "the old pad record holds the system buttons");
// Ударные YM2608 - образ ПЗУ чипа, 8 КБ, прошитый пользователем в область
// флеша (конфигуратор, ROM IMAGES). В прошивке его нет: это код Yamaha.
static_assert(platform::rom_area_bytes(platform::RomArea::Rhythm) == soundsinth::vgm::kRhythmRomBytes, "the rhythm ROM area is the chip ROM");
namespace {

using machine::config::ModRole;

// Числа ролей в настройках и в раскладке совпадают: иначе CAPS SHIFT из
// файла стал бы SYMBOL SHIFT на матрице.
static_assert(static_cast<uint8_t>(ModRole::None) == static_cast<uint8_t>(hid::ModRole::None), "roles: None");
static_assert(static_cast<uint8_t>(ModRole::CapsShift) == static_cast<uint8_t>(hid::ModRole::CapsShift), "roles: CapsShift");
static_assert(static_cast<uint8_t>(ModRole::SymbolShift) == static_cast<uint8_t>(hid::ModRole::SymbolShift), "roles: SymbolShift");

static_assert(machine::config::kJoyActions == hid::kJoyKeyActions && machine::config::kJoyKeysPerAction == hid::kJoyKeySlots,
              "joystick key table: the same shape in the settings and in the keyboard map");

hid::ModRole role_of(uint8_t v) {
    return static_cast<hid::ModRole>(v);
}

} // namespace

void config_apply(const machine::config::Settings& s) {
    // Плееру - его часть, до первого трека.
    player::PlayerSettings p;
    p.mod_panning       = s.mod_panning;
    p.mod_interpolation = s.mod_interpolation;
    p.ay_stereo         = s.ay_stereo;
    p.chiptune_ym       = s.ay_emulation >= static_cast<uint8_t>(machine::config::AyEmulation::Ym2149);
    p.rhythm_rom        = machine::config::rom_image(platform::RomArea::Rhythm);
    player::set_settings(p);
    player::set_user_volume(static_cast<uint8_t>(s.volume | (s.auto_volume != 0 ? player::kUserVolumeAutoBit : 0u)));

    hid::ModifierRoles roles;
    roles.right_shift = role_of(s.mod_right_shift);
    roles.left_ctrl   = role_of(s.mod_left_ctrl);
    roles.right_ctrl  = role_of(s.mod_right_ctrl);
    roles.left_alt    = role_of(s.mod_left_alt);
    roles.right_alt   = role_of(s.mod_right_alt);
    hid::usb_map_set_modifiers(roles);

    hid::MouseTuning mouse;
    mouse.speed        = s.mouse_speed;
    mouse.swap_buttons = s.mouse_swap_buttons != 0;
    mouse.autoswap     = s.mouse_autoswap != 0;
    hid::usb_map_set_mouse(mouse);

    // Геймпад USB на порту Kempston - по настройке: у машины порт бывает
    // свой. Стрелки клавиатуры (Win+F2) от неё не зависят. В конфигураторе
    // геймпад берётся всегда: его видят редактор геймпадов и USB HID TEST.
    const bool in_setup = platform::config_rom_active();
    hid::joystick_set_allowed(s.usb_gamepad != 0 || in_setup);
    hid::mouse_set_allowed(s.usb_mouse != 0 || in_setup);
    platform::usb_host_expect(machine::config::keyboard_enabled(s), !in_setup && machine::config::usb_medium_needed(s));
    hid::joystick_set_wide(s.joy_8bit != 0);
    uint32_t pad_bytes        = 0;
    const uint8_t* const pads = machine::config::pads_stored(&pad_bytes);
    hid::pad_store_set(pads, pad_bytes);
    hid::usb_map_set_joy_keys(s.joy_keys);

    // Носитель каждого эмулятора: выбор явный, подмены нет. Нет носителя
    // физически - эмулятор скажет машине, что карты нет. Выключенное
    // устройство портов не занимает, его носитель не важен.
    const auto medium = [](uint8_t v) { return v == static_cast<uint8_t>(machine::config::Media::Usb) ? hal::Medium::Usb : hal::Medium::Card; };
    storage::storage_set_emulator_medium(storage::SdOwner::DivMmc, medium(s.divmmc_card1));
    storage::storage_set_emulator_medium(storage::SdOwner::ZController, medium(s.zcontroller));
    storage::storage_set_emulator_medium(storage::SdOwner::DivMmc2, medium(s.divmmc_card2));

    // Частота карты: до запуска Core1, сам он к карте ещё не обращается.
    (void)sd::sd_card_set_speed(machine::config::kSdSpeedHz[s.sd_speed]);
}

} // namespace machine::config
