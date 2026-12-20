// SPDX-License-Identifier: MIT
#include "setup/tools/tool_pads.h"

#include <cstdio>
#include <cstring>
#include <iterator>

#include "util/le_bytes.h"

namespace setup::tools {

using namespace ui;

using namespace devices::hid;

namespace {

// Строки меню: назад, системная, модификатор, сочетания, профили.
constexpr uint8_t kMenuBack     = 0;
constexpr uint8_t kMenuSystem   = 1;
constexpr uint8_t kMenuModifier = 2;
constexpr uint8_t kMenuCombos   = 3;
constexpr uint8_t kMenuProfile  = 4;
constexpr uint8_t kMenuRows     = kMenuProfile + kPadProfiles;
// Строки экрана меню: BACK первой, через пустую вид геймпада и VID:PID, ниже
// через пустую пункты, профили - отдельной группой.
constexpr uint32_t kMenuInfoLine = 2;
constexpr uint32_t menu_line(uint8_t row) {
    return row == kMenuBack ? 0u : kMenuInfoLine + 2u + row + (row >= kMenuProfile ? 1u : 0u);
}
static_assert(menu_line(kMenuRows - 1u) < kToolBodyLines, "the gamepad menu fits above the hint");
constexpr uint32_t kTextLine = 2; // под BACK и пустой: шапка сочетаний, NO GAMEPAD
static_assert(kTextLine + 2u + kPadActions < kToolBodyLines, "the combos list fits above the hint");
// Профиль: имя - в заголовке рамки, список с первой строки.
constexpr uint32_t kRowsLines = kToolHintLine;
// Строка органа: имя и две ячейки событий (без и с модификатором).
constexpr uint32_t kNameCols  = 8;
constexpr uint32_t kCellCols  = 10; // знак курсора, 8 знаков события, знак курсора
constexpr uint8_t kFlashPolls = 4;  // подсветка назначенной строки, опросов watch

// Строки профиля: код строки - орган, kRowGroup + группа, kRowSpeed,
// kRowBack, kRowBlank или действие с профилем (kRowSave, kRowLoad,
// kRowPreset). Строка группы - и шапка колонок. Ячейка - орган, с
// kRowShift - его слой модификатора.
constexpr uint8_t kRowShift  = 0x80;
constexpr uint8_t kRowGroup  = 0xf0;
constexpr uint8_t kRowSave   = 0xf8;
constexpr uint8_t kRowLoad   = 0xf9;
constexpr uint8_t kRowPreset = 0xfa;
constexpr uint8_t kRowBlank  = 0xfd;
constexpr uint8_t kRowBack   = 0xfe;
constexpr uint8_t kRowSpeed  = 0xff;
constexpr uint8_t kRowFirst  = 2; // строка профиля после BACK и пустой

// Экран сочетаний: строка 0 - BACK, строка a + 1 - сочетание a.
constexpr uint8_t kComboBack = 0;
constexpr uint8_t combo_row(uint32_t a) {
    return static_cast<uint8_t>(a + 1u);
}
constexpr uint8_t combo_of(uint8_t row) {
    return static_cast<uint8_t>(row - 1u);
}
constexpr const char* kBack = " BACK [ESC]";

constexpr const char* kJoyNames[kJoyTargets] = {"RIGHT", "LEFT", "DOWN", "UP", "FIRE", "FIRE2", "FIRE3", "FIRE4"};
constexpr const char* kMouseNames[]          = {"MS UP", "MS DN", "MS LT", "MS RT", "MS L", "MS R", "MS M", "WH UP", "WH DN"};
static_assert(std::size(kMouseNames) == kPadMouseTargets, "a name per mouse target");
// Клавиши Спектрума по строкам матрицы клавиатуры.
constexpr const char* kKeyNames[kKeyboardRows * kKeyboardKeysPerRow] = {
    "CS", "Z", "X", "C", "V", "A", "S", "D", "F", "G", "Q",     "W", "E", "R", "T", "1",     "2",  "3", "4", "5",
    "0",  "9", "8", "7", "6", "P", "O", "I", "U", "Y", "ENTER", "L", "K", "J", "H", "SPACE", "SS", "M", "N", "B",
};
constexpr uint8_t kKeyCount                = kKeyboardRows * kKeyboardKeysPerRow;
constexpr const char* kAxisNames[kPadAxes] = {"X", "Y", "Z", "RX", "RY", "RZ", "SLIDER", "DIAL"};
constexpr const char* kActionNames[]       = {"PROFILE 1", "PROFILE 2", "PROFILE 3", "NMI", "RESET", "FULL RESET", "CONFIGURATOR"};
static_assert(std::size(kActionNames) == kPadActions, "a name per pad action");

// Цифры: 1..5 - строка 3, 0 и 9..6 - строка 4.
constexpr uint8_t digit(uint8_t d) {
    return d >= 1 && d <= 5 ? target_key(3, static_cast<uint8_t>(d - 1)) : target_key(4, static_cast<uint8_t>(d == 0 ? 0 : 10 - d));
}
constexpr uint8_t kCs    = target_key(0, 0);
constexpr uint8_t kEnter = target_key(6, 0);
constexpr uint8_t kSpace = target_key(7, 0);
constexpr uint8_t kSs    = target_key(7, 1);

// События по видам: одна или две цели.
struct Event {
    const char* name;
    uint8_t t[kPadTargets];
};
constexpr Event kJoyEvents[] = {
    {"UP", {target_joy(3), 0}},   {"DOWN", {target_joy(2), 0}},  {"LEFT", {target_joy(1), 0}},  {"RIGHT", {target_joy(0), 0}},
    {"FIRE", {target_joy(4), 0}}, {"FIRE2", {target_joy(5), 0}}, {"FIRE3", {target_joy(6), 0}}, {"FIRE4", {target_joy(7), 0}},
};
constexpr Event kMouseEvents[] = {
    {"UP", {target_mouse(PadMouse::Up), 0}},         {"DOWN", {target_mouse(PadMouse::Down), 0}},        {"LEFT", {target_mouse(PadMouse::Left), 0}},
    {"RIGHT", {target_mouse(PadMouse::Right), 0}},   {"L BTN", {target_mouse(PadMouse::ButtonL), 0}},    {"R BTN", {target_mouse(PadMouse::ButtonR), 0}},
    {"M BTN", {target_mouse(PadMouse::ButtonM), 0}}, {"WHEEL UP", {target_mouse(PadMouse::WheelUp), 0}}, {"WHEEL DOWN", {target_mouse(PadMouse::WheelDown), 0}},
};
constexpr Event kCursorEvents[] = {
    {"UP", {kCs, digit(7)}},
    {"DOWN", {kCs, digit(6)}},
    {"LEFT", {kCs, digit(5)}},
    {"RIGHT", {kCs, digit(8)}},
};
constexpr Event kSinclair1Events[] = {
    {"UP", {digit(9), 0}}, {"DOWN", {digit(8), 0}}, {"LEFT", {digit(6), 0}}, {"RIGHT", {digit(7), 0}}, {"FIRE", {digit(0), 0}},
};
constexpr Event kSinclair2Events[] = {
    {"UP", {digit(4), 0}}, {"DOWN", {digit(3), 0}}, {"LEFT", {digit(1), 0}}, {"RIGHT", {digit(2), 0}}, {"FIRE", {digit(5), 0}},
};
constexpr Event kKeyEvents[] = {
    {"ENTER", {kEnter, 0}}, {"SPACE", {kSpace, 0}}, {"BREAK", {kCs, kSpace}}, {"DELETE", {kCs, digit(0)}}, {"CS", {kCs, 0}}, {"SS", {kSs, 0}},
};

struct EventType {
    const char* name;
    const char* tag;   // в окне перед именем события
    const char* brief; // в списке, коротко; nullptr - имя цели (мышь)
    const Event* events;
    uint8_t count;
};
template <uint32_t N>
constexpr EventType type_of(const char* name, const char* tag, const char* brief, const Event (&e)[N]) {
    return {name, tag, brief, e, static_cast<uint8_t>(N)};
}
constexpr uint8_t kCustom    = 0; // до двух клавиш на выбор
constexpr EventType kTypes[] = {
    {"CUSTOM", "", "", nullptr, 0},
    type_of("KEMPSTON JOY", "KEMPSTON", "K", kJoyEvents),
    type_of("KEMPSTON MOUSE", "MOUSE", nullptr, kMouseEvents),
    type_of("CURSOR", "CURSOR", "CUR", kCursorEvents),
    type_of("SINCLAIR 1", "SINCLAIR 1", "S1", kSinclair1Events),
    type_of("SINCLAIR 2", "SINCLAIR 2", "S2", kSinclair2Events),
    type_of("KEYS", "KEY", "", kKeyEvents),
};
constexpr uint8_t kTypeCount = std::size(kTypes);

bool is_key(uint8_t t) {
    return t >= kTargetKeyFirst && t <= kTargetKeyLast;
}

// У вида есть клавиши: CUSTOM и виды из клавиш Спектрума.
bool has_keys(uint8_t type) {
    return type == kCustom || is_key(kTypes[type].events[0].t[0]);
}

// Вид и событие по целям; не найдено - CUSTOM.
void recognize(const uint8_t* t, uint8_t& type, uint8_t& event) {
    type  = kCustom;
    event = 0;
    for (uint8_t y = 1; y < kTypeCount; ++y) {
        for (uint8_t e = 0; e < kTypes[y].count; ++e) {
            const uint8_t* x = kTypes[y].events[e].t;
            if ((x[0] == t[0] && x[1] == t[1]) || (x[0] == t[1] && x[1] == t[0])) {
                type  = y;
                event = e;
                return;
            }
        }
    }
}

// Направление коротко: UP DN LT RT.
const char* brief_name(const char* n) {
    if (std::strcmp(n, "DOWN") == 0) return "DN";
    if (std::strcmp(n, "LEFT") == 0) return "LT";
    if (std::strcmp(n, "RIGHT") == 0) return "RT";
    return n;
}

// Событие полностью (до 16 знаков) или коротко для списка.
void event_text(char* out, uint32_t cap, const uint8_t* t, bool brief = false) {
    uint8_t type  = 0;
    uint8_t event = 0;
    recognize(t, type, event);
    const EventType& y = kTypes[type];
    const char* name   = type != kCustom ? y.events[event].name : "";
    if (type != kCustom && !brief) {
        std::snprintf(out, cap, "%s %s", y.tag, name);
    } else if (type != kCustom && y.brief == nullptr) {
        std::snprintf(out, cap, "%s", pad_target_name(t[0]));
    } else if (type != kCustom) {
        std::snprintf(out, cap, *y.brief != 0 ? "%s %s" : "%s%s", y.brief, brief_name(name));
    } else if (t[0] != kTargetNone && t[1] != kTargetNone) {
        std::snprintf(out, cap, "%s+%s", pad_target_name(t[0]), pad_target_name(t[1]));
    } else {
        std::snprintf(out, cap, "%s", pad_target_name(t[0] != kTargetNone ? t[0] : t[1]));
    }
}

// Клавиша Спектрума по знаку с клавиатуры. kTargetNone - такой нет.
uint8_t key_of_char(uint8_t ch) {
    if (ch >= 'a' && ch <= 'z') ch = static_cast<uint8_t>(ch - 'a' + 'A');
    if (ch == ' ') return kSpace;
    for (uint8_t i = 0; i < kKeyCount; ++i) {
        if (kKeyNames[i][1] == 0 && static_cast<uint8_t>(kKeyNames[i][0]) == ch) return static_cast<uint8_t>(kTargetKeyFirst + i);
    }
    return kTargetNone;
}

// Группы списка по порядку.
enum Group : uint8_t { GroupDpad, GroupLStick, GroupRStick, GroupButtons, GroupShoulders, GroupTriggers, GroupMenu, GroupAxes, GroupCount };
// Строк профиля: семь служебных, шапки групп, органы.
constexpr uint32_t kMaxRows = 7u + GroupCount + kPadControls;
static_assert(kRowGroup + GroupCount <= kRowSave && kRowPreset < kRowBlank, "row codes do not overlap");

const char* group_name(uint8_t g, PadKind pad) {
    static constexpr const char* kNames[GroupCount] = {"D-PAD", "L STICK", "R STICK", "BUTTONS", "BUMPERS", "TRIGGERS", "MENU", "AXES"};
    return g == GroupLStick && pad == PadKind::Hid ? "STICK" : kNames[g];
}

// Слово в списке через пробел.
bool listed(const char* list, const char* word) {
    char w[16];
    std::snprintf(w, sizeof(w), " %s ", word);
    return std::strstr(list, w) != nullptr;
}

constexpr uint16_t kHidden = 0xffff;
// Место органа в списке: группа * kGroupStride + ранг в группе. Ранги:
// названные кнопки и оси - по номеру органа, безымянные кнопки и курки - за
// ними (kRankAfterNamed + номер), нажатие стика - kRankStickPress после
// четырёх направлений.
constexpr uint32_t kGroupStride    = 64;
constexpr uint32_t kRankAfterNamed = 8;
constexpr uint32_t kRankStickPress = 4;
constexpr uint8_t group_of(uint16_t place) {
    return static_cast<uint8_t>(place / kGroupStride);
}

// Место органа в списке, kHidden - не показывается (курок в покое). name -
// имя в группе, до 10 знаков.
uint16_t organ(uint8_t c, PadKind pad, char* name, uint32_t cap) {
    static constexpr const char* kDir[4] = {"UP", "DOWN", "LEFT", "RIGHT"};
    const auto at                        = [](uint8_t g, uint32_t rank) { return static_cast<uint16_t>(g * kGroupStride + rank); };
    if (c < kPadHatFirst) {
        const char* n = pad_button_name(pad, c);
        if (n == nullptr) {
            std::snprintf(name, cap, "BTN %u", static_cast<unsigned>(c + 1));
            return at(GroupButtons, kRankAfterNamed + c);
        }
        std::snprintf(name, cap, "%s", n);
        if (listed(" LS L3 RS R3 ", n)) {
            std::snprintf(name, cap, "PRESS");
            return at(n[0] == 'L' ? GroupLStick : GroupRStick, kRankStickPress);
        }
        if (listed(" LB RB L1 R1 L R ", n)) return at(GroupShoulders, c);
        if (listed(" L2 R2 ZL ZR ", n)) return at(GroupTriggers, c);
        if (listed(" BACK START GUIDE SELECT SHARE OPTIONS CREATE PS MINUS PLUS HOME CAPTURE ", n)) return at(GroupMenu, c);
        return at(GroupButtons, kRankAfterNamed + c);
    }
    if (c < kPadAxisFirst) {
        static constexpr uint8_t kHatDir[4] = {0, 3, 1, 2}; // шляпка: вверх, вправо, вниз, влево
        const uint8_t d                     = kHatDir[c - kPadHatFirst];
        std::snprintf(name, cap, "%s", kDir[d]);
        return at(GroupDpad, d);
    }
    const uint8_t a    = static_cast<uint8_t>((c - kPadAxisFirst) / 2);
    const uint8_t high = static_cast<uint8_t>((c - kPadAxisFirst) % 2);
    const auto axis    = [](Axis x) { return static_cast<uint8_t>(x); };
    // X и RX: к минимуму влево; Y и RY: к минимуму вверх.
    const auto dir = [high](bool horizontal) { return static_cast<uint8_t>((horizontal ? 2 : 0) + high); };
    if (a <= axis(Axis::Y)) {
        std::snprintf(name, cap, "%s", kDir[dir(a == axis(Axis::X))]);
        return at(GroupLStick, dir(a == axis(Axis::X)));
    }
    if (pad != PadKind::Hid && (a == axis(Axis::Rx) || a == axis(Axis::Ry))) {
        std::snprintf(name, cap, "%s", kDir[dir(a == axis(Axis::Rx))]);
        return at(GroupRStick, dir(a == axis(Axis::Rx)));
    }
    const char* trigger = a == axis(Axis::Z) || a == axis(Axis::Rz) ? pad_trigger_name(pad, a == axis(Axis::Rz)) : nullptr;
    std::snprintf(name, cap, "%s %c", kAxisNames[a], high != 0 ? '+' : '-');
    if (trigger != nullptr) {
        // Курок в покое у нижнего края: нижняя половина не событие.
        if (high == 0) return kHidden;
        std::snprintf(name, cap, "%s", trigger);
        return at(GroupTriggers, kRankAfterNamed + c);
    }
    return at(GroupAxes, c);
}

// Полное имя органа, до 14 знаков: L STICK UP, D-PAD LEFT, CROSS.
void control_name(char* out, uint32_t cap, uint8_t c, PadKind pad) {
    char name[16];
    const uint8_t g = group_of(organ(c, pad, name, sizeof(name)));
    if (c < kPadHatFirst) {
        const char* n = pad_button_name(pad, c);
        if (n != nullptr) {
            std::snprintf(out, cap, "%s", n);
        } else {
            std::snprintf(out, cap, "BUTTON %u", static_cast<unsigned>(c + 1));
        }
    } else if (g == GroupDpad || g == GroupLStick || g == GroupRStick) {
        std::snprintf(out, cap, "%.7s %.6s", group_name(g, pad), name); // группа до 7 знаков, направление до 5
    } else {
        std::snprintf(out, cap, "%s", name);
    }
}

// Орган в PadSystem и PadModifier хранится номером + 1: 0 - органа нет.
constexpr uint8_t button_code(uint32_t control) {
    return static_cast<uint8_t>(control + 1u);
}
constexpr uint8_t control_of(uint8_t code) {
    return static_cast<uint8_t>(code - 1u);
}

// Имя органа по коду из PadSystem, "-" - нет.
void button_name(char* out, uint32_t cap, uint8_t c1, PadKind pad) {
    if (c1 == 0 || c1 > kPadControls) {
        std::snprintf(out, cap, "-");
    } else {
        control_name(out, cap, control_of(c1), pad);
    }
}

// Системная по умолчанию - GUIDE, PS или HOME.
PadSystem default_system(PadKind pad) {
    PadSystem s{};
    for (uint8_t b = 0; b < kMaxButtons; ++b) {
        const char* name = pad_button_name(pad, b);
        if (name != nullptr && listed(" GUIDE PS HOME ", name)) s.button = button_code(kPadButtonFirst + b);
    }
    return s;
}

// Скорость мыши: ступени 1..kPadMouseSpeeds, в байте профиля - 2..9; иное -
// умолчание.
int mouse_level(const PadProfile& p) {
    const uint8_t v = p.mouse_speed;
    return v >= 2 && v < 2 + kPadMouseSpeeds ? v - 1 : kPadMouseSpeedDefault;
}
constexpr uint8_t mouse_speed_byte(int level) {
    return static_cast<uint8_t>(level + 1);
}

// Значение по кругу: тип, событие, клавиша, геймпад.
uint8_t step(uint8_t at, uint32_t n, bool back) {
    return value_step(at, back ? -1 : 1, n, true);
}

bool is_group(uint8_t code) {
    return code >= kRowGroup && code < kRowGroup + GroupCount;
}

// Строка, на которую курсор не встаёт.
bool is_label(uint8_t code) {
    return is_group(code) || code == kRowBlank;
}

constexpr uint8_t kNoTargets[kPadTargets] = {};

} // namespace

const char* pad_target_name(uint8_t t) {
    if (t >= kTargetJoyFirst && t < kTargetJoyFirst + kJoyTargets) return kJoyNames[t - kTargetJoyFirst];
    if (const uint32_t k = static_cast<uint32_t>(t - kTargetKeyFirst); is_key(t) && k < std::size(kKeyNames)) return kKeyNames[k];
    if (t >= kTargetMouseFirst && t <= kTargetMouseLast) return kMouseNames[t - kTargetMouseFirst];
    return "-";
}

void PadEditor::open(PadStore* store, const uint8_t* saved, uint32_t saved_bytes, uint8_t* file) {
    store_       = store;
    file_        = file;
    file_op_     = ToolFile::None;
    note_        = nullptr;
    saved_       = saved;
    saved_bytes_ = saved_bytes < sizeof(PadStore) ? saved_bytes : sizeof(PadStore);
    view_        = View::Menu;
    wait_        = Wait::None;
    menu_        = kMenuSystem;
    close_       = false;
}

// Отличие от флеша; хвост, которого в записи прежней прошивки нет, и
// отсутствующая запись - нули.
bool PadEditor::dirty() const {
    const auto* now  = reinterpret_cast<const uint8_t*>(store_);
    const uint32_t n = saved_ != nullptr ? saved_bytes_ : 0;
    if (n != 0 && std::memcmp(now, saved_, n) != 0) return true;
    for (uint32_t i = n; i < sizeof(PadStore); ++i) {
        if (now[i] != 0) return true;
    }
    return false;
}

int PadEditor::entry_shown(const PadLive& p) const {
    const PadEntry* e = pad_entry_find(store_->entry, p.vid, p.pid, p.serial_crc);
    return e != nullptr ? static_cast<int>(e - store_->entry) : -1;
}

// Без своей записи - пресет вида, без пресета - умолчания.
PadEditor::Src PadEditor::src(const PadLive& p) const {
    if (const int i = entry_shown(p); i >= 0) return {store_->entry[i].profile, &store_->system[i], &store_->modifier[i]};
    if (const PadSet* s = pad_preset(p.kind); s != nullptr) return {s->profile, &s->system, &s->modifier};
    return {nullptr, nullptr, nullptr};
}

const PadProfile& PadEditor::shown(const PadLive& p) const {
    const Src s = src(p);
    return s.profile != nullptr ? s.profile[profile_] : kDefaultPadProfile;
}

PadSystem PadEditor::shown_system(const PadLive& p) const {
    const Src s = src(p);
    return s.system != nullptr ? *s.system : default_system(p.kind);
}

uint8_t PadEditor::shown_modifier(const PadLive& p) const {
    const Src s = src(p);
    return s.modifier != nullptr ? s.modifier->button : 0;
}

// Открытый профиль, как его видит редактор: органы и слой модификатора.
void PadEditor::one_of(const PadLive& p, PadOne& o) const {
    const Src s = src(p);
    o.profile   = s.profile != nullptr ? s.profile[profile_] : kDefaultPadProfile;
    if (s.modifier != nullptr) {
        std::memcpy(o.layer, s.modifier->target[profile_], sizeof(o.layer));
    } else {
        std::memset(o.layer, 0, sizeof(o.layer));
    }
}

void PadEditor::one_apply(const PadLive& p, const PadOne& o) {
    const uint8_t i                    = entry_for_edit(p);
    store_->entry[i].profile[profile_] = o.profile;
    std::memcpy(store_->modifier[i].target[profile_], o.layer, sizeof(o.layer));
}

// SAVE TO FILE, LOAD FROM FILE, DEFAULT PRESET открытого профиля. Диалог
// файла - у меню: профиль в буфер, просьба - через экран. true - запись
// изменилась.
bool PadEditor::profile_action(const PadLive& p, uint8_t code) {
    if (code == kRowPreset) {
        PadOne o{};
        const PadSet* b = pad_preset(p.kind);
        o.profile       = b != nullptr ? b->profile[profile_] : kDefaultPadProfile;
        if (b != nullptr) std::memcpy(o.layer, b->modifier.target[profile_], sizeof(o.layer));
        one_apply(p, o);
        note_ = "PRESET SET.";
        return true;
    }
    if (code == kRowSave) {
        PadOne o;
        one_of(p, o);
        pad_file_build(o, p.kind, file_);
    }
    file_op_    = code == kRowSave ? ToolFile::Save : ToolFile::Load;
    file_kind_  = ui::file_kind_of(static_cast<uint8_t>(p.kind), profile_);
    file_asked_ = false;
    return false;
}

// Своя запись геймпада для правки; создаёт её и сдвигает store_: найденная
// по модели копируется в новую, чтобы правка не задела второй такой же
// геймпад с другим номером. Новая встаёт первой, пятая уходит.
uint8_t PadEditor::entry_for_edit(const PadLive& p) {
    for (uint8_t i = 0; i < kPadEntries; ++i) {
        const PadEntry& e = store_->entry[i];
        if (util::le16(e.vid) == p.vid && util::le16(e.pid) == p.pid && util::le32(e.serial_crc) == p.serial_crc) return i;
    }
    PadEntry fresh{};
    util::put_le16(fresh.vid, p.vid);
    util::put_le16(fresh.pid, p.pid);
    util::put_le32(fresh.serial_crc, p.serial_crc);
    // Копии до сдвига записей: src указывает в них.
    const Src s = src(p);
    for (uint8_t i = 0; i < kPadProfiles; ++i) {
        fresh.profile[i] = s.profile != nullptr ? s.profile[i] : kDefaultPadProfile;
    }
    const PadSystem sys   = s.system != nullptr ? *s.system : default_system(p.kind);
    const PadModifier mod = s.modifier != nullptr ? *s.modifier : PadModifier{};
    std::memmove(store_->entry + 1, store_->entry, sizeof(PadEntry) * (kPadEntries - 1));
    std::memmove(store_->system + 1, store_->system, sizeof(PadSystem) * (kPadEntries - 1));
    std::memmove(store_->modifier + 1, store_->modifier, sizeof(PadModifier) * (kPadEntries - 1));
    store_->entry[0]    = fresh;
    store_->system[0]   = sys;
    store_->modifier[0] = mod;
    return 0;
}

// Строки профиля: скорость мыши и действия с профилем, затем группы, в
// группе органы по порядку; событие с модификатором - во второй колонке той
// же строки.
uint32_t PadEditor::rows(const PadLive& p, uint8_t* out) const {
    static_assert(kMaxRows <= kRowsCap, "the profile rows fit the editor cache");
    if (rows_n_ == 0 || rows_present_ != p.present || rows_kind_ != p.kind) {
        rows_n_       = static_cast<uint8_t>(build_rows(p, rows_));
        rows_present_ = p.present;
        rows_kind_    = p.kind;
    }
    std::memcpy(out, rows_, rows_n_);
    return rows_n_;
}

uint32_t PadEditor::build_rows(const PadLive& p, uint8_t* out) const {
    uint16_t at[kPadControls];
    uint8_t ctl[kPadControls];
    uint32_t n = 0;
    char name[16];
    for (uint8_t c = 0; c < kPadControls; ++c) {
        if ((p.present >> c & 1u) == 0) continue;
        const uint16_t a = organ(c, p.kind, name, sizeof(name));
        if (a == kHidden) continue;
        uint32_t i = n++;
        for (; i > 0 && at[i - 1] > a; --i) {
            at[i]  = at[i - 1];
            ctl[i] = ctl[i - 1];
        }
        at[i]  = a;
        ctl[i] = c;
    }
    uint32_t r    = 0;
    out[r++]      = kRowBack;
    out[r++]      = kRowBlank;
    out[r++]      = kRowSpeed;
    out[r++]      = kRowLoad;
    out[r++]      = kRowSave;
    out[r++]      = kRowPreset;
    out[r++]      = kRowBlank;
    uint8_t group = GroupCount;
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t g = group_of(at[i]);
        if (g != group) {
            group    = g;
            out[r++] = static_cast<uint8_t>(kRowGroup + g);
        }
        out[r++] = ctl[i];
    }
    return r;
}

const uint8_t* PadEditor::targets(const PadLive& p, uint8_t code) const {
    const auto c = static_cast<uint8_t>(code & ~kRowShift);
    if ((code & kRowShift) == 0) return shown(p).target[c];
    const Src s = src(p);
    return s.modifier != nullptr ? s.modifier->target[profile_][c] : kNoTargets;
}

uint8_t* PadEditor::targets_mut(const PadLive& p, uint8_t code) {
    const uint8_t i = entry_for_edit(p);
    const auto c    = static_cast<uint8_t>(code & ~kRowShift);
    return (code & kRowShift) != 0 ? store_->modifier[i].target[profile_][c] : store_->entry[i].profile[profile_].target[c];
}

// Системная и модификатор сами ничего не нажимают.
bool PadEditor::locked(const PadLive& p, uint8_t code) const {
    const auto c1 = static_cast<uint8_t>((code & ~kRowShift) + 1u);
    return c1 == shown_system(p).button || c1 == shown_modifier(p);
}

void PadEditor::go_to(const uint8_t* r, uint32_t n, uint8_t code) {
    for (uint32_t i = 0; i < n; ++i) {
        if (r[i] == code) row_ = static_cast<uint8_t>(i);
    }
    scroll_to_row(n);
}

// Окно профиля: не влезло - метки "---" сверху и снизу.
void PadEditor::scroll_to_row(uint32_t n) {
    (void)list_window(n, kRowsLines, row_, top_);
}

void PadEditor::flash(uint8_t row) {
    flash_     = kFlashPolls;
    flash_row_ = row;
}

// Кнопка геймпада для системной или модификатора (только кнопки, не
// крестовина). Системная снимает её с модификатора и сочетаний,
// модификатор - с системной.
bool PadEditor::capture_menu_button(const PadLive& p, uint8_t control) {
    if (control >= kPadHatFirst) return false;
    const uint8_t c1 = button_code(control);
    const uint8_t i  = entry_for_edit(p);
    PadSystem& s     = store_->system[i];
    uint8_t& mod     = store_->modifier[i].button;
    if (menu_ == kMenuSystem) {
        s.button = c1;
        if (mod == c1) mod = 0;
        for (uint8_t& c : s.combo) {
            if (c == c1) c = 0;
        }
    } else {
        mod = c1;
        if (s.button == c1) s.button = 0;
    }
    flash(menu_);
    wait_ = Wait::None;
    return true;
}

// Кнопка или крестовина для сочетания строки row_; с других сочетаний
// она снимается. Системная кнопка сочетанием не бывает.
bool PadEditor::capture_combo(const PadLive& p, uint8_t control) {
    const uint8_t c1 = button_code(control);
    if (control >= kPadAxisFirst || c1 == shown_system(p).button) return false;
    PadSystem& s = store_->system[entry_for_edit(p)];
    for (uint8_t& c : s.combo) {
        if (c == c1) c = 0;
    }
    s.combo[combo_of(row_)] = c1;
    flash(row_);
    wait_ = Wait::None;
    return true;
}

bool PadEditor::menu_key(const PadLive& p, uint8_t k, uint32_t n) {
    switch (k) {
        case kToolKeyUp:
        case kToolKeyDown:
            menu_ = list_move(menu_, kMenuRows, k == kToolKeyUp ? -1 : 1);
            break;
        case kToolKeyLeft:
        case kToolKeyRight:
            pad_ = step(pad_, n, k == kToolKeyLeft);
            break;
        case kToolKeyEnter:
            flash_ = 0; // подсветка - строки меню, не нового экрана
            if (menu_ == kMenuBack) {
                close_ = true;
            } else if (menu_ >= kMenuProfile) {
                profile_ = static_cast<uint8_t>(menu_ - kMenuProfile);
                view_    = View::Controls;
                row_     = kRowFirst;
                top_     = 0;
            } else if (menu_ == kMenuCombos) {
                view_ = View::Combos;
                row_  = combo_row(0);
            } else {
                wait_ = Wait::Button;
            }
            break;
        case kToolKeyDel:
            if (menu_ == kMenuSystem) {
                store_->system[entry_for_edit(p)].button = 0;
            } else if (menu_ == kMenuModifier) {
                store_->modifier[entry_for_edit(p)].button = 0;
            } else {
                break;
            }
            return true;
        default:
            break;
    }
    return false;
}

bool PadEditor::controls_key(const PadLive& p, uint8_t k) {
    uint8_t r[kMaxRows];
    const uint32_t n = rows(p, r);
    if (row_ >= n) row_ = kRowFirst;
    const uint8_t code = r[row_];
    if (k == kToolKeyEsc || (code == kRowBack && k == kToolKeyEnter)) {
        view_ = View::Menu;
        return false;
    }
    if (k == kToolKeyUp || k == kToolKeyDown) {
        row_ = list_move(row_, n, k == kToolKeyUp ? -1 : 1, [&](uint8_t i) { return !is_label(r[i]); });
        scroll_to_row(n);
        return false;
    }
    if (code == kRowBack) return false;
    if (code == kRowSave || code == kRowLoad || code == kRowPreset) return k == kToolKeyEnter && profile_action(p, code);
    if (code == kRowSpeed) {
        // Скорость мыши - ступенью (mouse_level, mouse_speed_byte).
        if (k != kToolKeyLeft && k != kToolKeyRight) return false;
        const int now = mouse_level(shown(p)) + (k == kToolKeyRight ? 1 : -1);
        if (now < 1 || now > kPadMouseSpeeds) return false;
        store_->entry[entry_for_edit(p)].profile[profile_].mouse_speed = mouse_speed_byte(now);
        return true;
    }
    if (locked(p, code)) return false;
    // Ячейка: колонка 1 - событие, колонка 2 - с модификатором.
    if (k == kToolKeyLeft || k == kToolKeyRight) {
        col_ = shown_modifier(p) != 0 && k == kToolKeyRight ? 1 : 0;
        return false;
    }
    const auto cell = static_cast<uint8_t>(code | (shift_column(shown_modifier(p)) != 0 ? kRowShift : 0));
    if (k == kToolKeyEnter) {
        dlg_      = Dialog{};
        dlg_.code = cell;
        std::memcpy(dlg_.t, targets(p, cell), sizeof(dlg_.t));
        recognize(dlg_.t, dlg_.type, dlg_.event);
        dlg_.shift = (cell & kRowShift) != 0;
        wait_      = Wait::Dialog;
        return false;
    }
    // DEL - пусто; буква, цифра или пробел - эта клавиша, без диалога.
    const uint8_t t = k == kToolKeyDel ? kTargetNone : key_of_char(k);
    if (t == kTargetNone && k != kToolKeyDel) return false;
    uint8_t* dst = targets_mut(p, cell);
    dst[0]       = t;
    dst[1]       = kTargetNone;
    flash(row_);
    return true;
}

bool PadEditor::field_shown(const PadLive& p, uint8_t f) const {
    switch (f) {
        case FieldEvent:
            return dlg_.type != kCustom;
        case FieldKey1:
        case FieldKey2:
            return has_keys(dlg_.type);
        case FieldModifier:
            return shown_modifier(p) != 0;
        default:
            return true;
    }
}

// Клавиши готового события видны, но правятся только в CUSTOM.
bool PadEditor::field_selectable(const PadLive& p, uint8_t f) const {
    return field_shown(p, f) && ((f != FieldKey1 && f != FieldKey2) || dlg_.type == kCustom);
}

uint8_t PadEditor::dialog_target() const {
    return static_cast<uint8_t>((dlg_.code & ~kRowShift) | (dlg_.shift ? kRowShift : 0));
}

// Событие - в ячейку диалога; прежняя ячейка очищается, событие в новой
// заменяется.
bool PadEditor::apply(const PadLive& p) {
    uint8_t t[kPadTargets] = {dlg_.t[0], dlg_.t[1]};
    if (t[0] == kTargetNone || t[0] == t[1]) {
        t[0] = t[0] == kTargetNone ? t[1] : t[0];
        t[1] = kTargetNone;
    }
    const uint8_t to = dialog_target();
    if (to != dlg_.code) {
        uint8_t* from = targets_mut(p, dlg_.code);
        from[0] = from[1] = kTargetNone;
    }
    std::memcpy(targets_mut(p, to), t, sizeof(t));
    wait_ = Wait::None;
    uint8_t r[kMaxRows];
    go_to(r, rows(p, r), static_cast<uint8_t>(to & ~kRowShift));
    col_ = dlg_.shift ? 1 : 0;
    flash(row_);
    return true;
}

bool PadEditor::dialog_key(const PadLive& p, uint8_t k) {
    Dialog& d          = dlg_;
    const bool key_row = d.field == FieldKey1 || d.field == FieldKey2;
    switch (k) {
        case kToolKeyEsc:
            wait_ = Wait::None;
            return false;
        case kToolKeyUp:
        case kToolKeyDown:
            d.field = list_move(d.field, FieldCount, k == kToolKeyUp ? -1 : 1, [&](uint8_t f) { return field_selectable(p, f); });
            return false;
        case kToolKeyEnter:
            if (d.field == FieldModifier) {
                d.shift = !d.shift;
            } else if (d.field == FieldApply) {
                return apply(p);
            } else if (d.field == FieldCancel) {
                wait_ = Wait::None;
            } else {
                d.field = FieldApply;
            }
            return false;
        case kToolKeyLeft:
        case kToolKeyRight: {
            const bool back = k == kToolKeyLeft;
            if (d.field == FieldType) {
                d.type  = step(d.type, kTypeCount, back);
                d.event = 0;
                if (d.type != kCustom) {
                    std::memcpy(d.t, kTypes[d.type].events[0].t, sizeof(d.t));
                } else if (!(is_key(d.t[0]) || d.t[0] == kTargetNone) || !(is_key(d.t[1]) || d.t[1] == kTargetNone)) {
                    d.t[0] = d.t[1] = kTargetNone;
                }
            } else if (d.field == FieldEvent) {
                d.event = step(d.event, kTypes[d.type].count, back);
                std::memcpy(d.t, kTypes[d.type].events[d.event].t, sizeof(d.t));
            } else if (key_row) {
                // Пусто, затем клавиши по матрице.
                uint8_t& key = key_slot();
                const auto i = static_cast<uint8_t>(is_key(key) ? key - kTargetKeyFirst + 1 : 0);
                const auto j = step(i, kKeyCount + 1u, back);
                key          = j == 0 ? kTargetNone : static_cast<uint8_t>(kTargetKeyFirst + j - 1);
            } else if (d.field == FieldModifier) {
                d.shift = !d.shift;
            }
            return false;
        }
        case kToolKeyDel:
            if (key_row) key_slot() = kTargetNone;
            return false;
        default:
            if (key_row && key_of_char(k) != kTargetNone) key_slot() = key_of_char(k);
            return false;
    }
}

bool PadEditor::combos_key(const PadLive& p, uint8_t k) {
    switch (k) {
        case kToolKeyUp:
        case kToolKeyDown:
            row_ = list_move(row_, combo_row(kPadActions), k == kToolKeyUp ? -1 : 1);
            break;
        case kToolKeyLeft:
        case kToolKeyRight:
            row_ = k == kToolKeyLeft ? kComboBack : combo_row(kPadActions - 1u);
            break;
        case kToolKeyEsc:
            view_ = View::Menu;
            break;
        case kToolKeyEnter:
            if (row_ == kComboBack) {
                view_ = View::Menu;
            } else {
                wait_ = Wait::Button;
            }
            break;
        case kToolKeyDel:
            if (row_ == kComboBack) break;
            store_->system[entry_for_edit(p)].combo[combo_of(row_)] = 0;
            return true;
        default:
            break;
    }
    return false;
}

ToolFile PadEditor::file_request(uint8_t& kind) {
    if (file_op_ == ToolFile::None || file_asked_) return ToolFile::None;
    file_asked_ = true;
    kind        = file_kind_;
    return file_op_;
}

bool PadEditor::file_done(bool ok, const PadLive* live, uint32_t n) {
    const ToolFile op = file_op_;
    file_op_          = ToolFile::None;
    note_             = nullptr;
    if (!ok) return false;
    if (op == ToolFile::Save) {
        note_ = "FILE SAVED.";
        return false;
    }
    PadOne o;
    if (n == 0 || !pad_file_read(file_, kPadFileBytes, o)) return false;
    one_apply(live[pad_ < n ? pad_ : 0], o);
    note_ = "FILE LOADED.";
    return true;
}

bool PadEditor::key(uint8_t k, const PadLive* live, uint32_t n) {
    note_ = nullptr;
    if (store_ == nullptr || n == 0) {
        view_  = View::Menu;
        wait_  = Wait::None;
        close_ = k == kToolKeyEnter; // на экране один пункт - BACK
        return false;
    }
    if (pad_ >= n) pad_ = 0;
    const PadLive& p = live[pad_];
    if (wait_ == Wait::Button) {
        if (k == kToolKeyEsc) wait_ = Wait::None;
        return false;
    }
    if (wait_ == Wait::Dialog) return dialog_key(p, k);
    if (view_ == View::Controls) return controls_key(p, k);
    if (view_ == View::Combos) return combos_key(p, k);
    return menu_key(p, k, n);
}

namespace {

// Номер младшего поднятого разряда; m не ноль.
uint8_t lowest_bit(PadControls m) {
    uint8_t i = 0;
    while ((m >> i & 1u) == 0) {
        ++i;
    }
    return i;
}

} // namespace

// Сменился геймпад (или появился): нажатое на нём сейчас - его покой
// (курок у края, залипшая кнопка), курсор за ним не идёт, пока не
// отпустят; экран - в меню.
bool PadEditor::pad_switched(const PadLive& p) {
    if (p.vid == last_vid_ && p.pid == last_pid_ && p.serial_crc == last_crc_) return false;
    last_vid_     = p.vid;
    last_pid_     = p.pid;
    last_crc_     = p.serial_crc;
    resting_      = p.pressed;
    last_pressed_ = 0;
    held_         = -1;
    view_         = View::Menu;
    wait_         = Wait::None;
    flash_        = 0;
    return true;
}

// Орган берётся, когда его держат два опроса подряд (не меньше 50 мс):
// дрожащий у порога не считается. now - нажатые не в покое; возврат -
// взятый орган, -1 - нет.
int PadEditor::debounced_control(PadControls now) {
    const PadControls rose = now & ~last_pressed_;
    last_pressed_          = now;
    if (rose != 0) {
        held_ = static_cast<int8_t>(lowest_bit(rose));
        return -1;
    }
    const int c = held_;
    held_       = -1;
    return c >= 0 && (now >> c & 1u) != 0 ? c : -1;
}

bool PadEditor::watch(const PadLive* live, uint32_t n) {
    if (n == 0) {
        const bool had = last_vid_ != 0 || last_pid_ != 0;
        last_vid_ = last_pid_ = 0;
        view_                 = View::Menu;
        wait_                 = Wait::None;
        flash_                = 0;
        return had;
    }
    if (pad_ >= n) pad_ = 0;
    const PadLive& p = live[pad_];
    bool redraw      = false;
    if (flash_ != 0) {
        --flash_;
        redraw = flash_ == 0;
    }
    if (pad_switched(p)) return true;
    resting_              &= p.pressed;
    const PadControls now  = p.pressed & p.present & ~resting_;
    if (now != last_pressed_) redraw = true;
    const int taken = debounced_control(now);
    if (taken < 0) return redraw;
    const auto c = static_cast<uint8_t>(taken);
    if (wait_ == Wait::Button) return (view_ == View::Menu ? capture_menu_button(p, c) : capture_combo(p, c)) || redraw;
    if (view_ != View::Controls || wait_ != Wait::None) return redraw;
    // При зажатом модификаторе - колонка модификатора.
    const uint8_t mod  = shown_modifier(p);
    const bool shifted = mod != 0 && mod != c + 1u && (now >> (mod - 1u) & 1u) != 0;
    uint8_t r[kMaxRows];
    go_to(r, rows(p, r), c);
    col_ = shifted ? 1 : 0;
    return true;
}

// Третья строка подсказки: сохранено ли.
void PadEditor::render_saved(ToolScreen& scr, const char* idle) const {
    if (dirty()) {
        scr.put(kToolHintLine + 2, "* NOT SAVED: SAVE IN MENU.", kToolYellow);
    } else {
        scr.put(kToolHintLine + 2, idle, kToolCyan);
    }
}

void PadEditor::render_menu(ToolScreen& scr, const PadLive& p, uint32_t n) const {
    const PadSystem sys = shown_system(p);
    const auto attr     = [this](uint8_t row) { return flash_ != 0 && flash_row_ == row ? kToolYellow : (menu_ == row ? kToolBar : kToolInk); };
    scr.put(menu_line(kMenuBack), kBack, attr(kMenuBack));
    // Подпись короче пунктов: "VID:PID  045E:02EA 1/2 *" - 25 знаков из 28.
    scr.putf(kMenuInfoLine, kToolInk, " %-9s%s", "TYPE", pad_kind_name(p.kind));
    scr.putf(kMenuInfoLine + 1u, kToolInk, " %-9s%04X:%04X %u/%u%s", "VID:PID", p.vid, p.pid, pad_ + 1u, static_cast<unsigned>(n), dirty() ? " *" : "");
    const bool asking = wait_ == Wait::Button;
    char name[16];
    button_name(name, sizeof(name), sys.button, p.kind);
    scr.putf(menu_line(kMenuSystem), attr(kMenuSystem), " %-16s%s", "SYSTEM BUTTON", asking && menu_ == kMenuSystem ? "?" : name);
    button_name(name, sizeof(name), shown_modifier(p), p.kind);
    scr.putf(menu_line(kMenuModifier), attr(kMenuModifier), " %-16s%s", "MODIFIER", asking && menu_ == kMenuModifier ? "?" : name);
    unsigned set = 0;
    for (const uint8_t c : sys.combo) {
        set += c != 0 ? 1u : 0u;
    }
    scr.putf(menu_line(kMenuCombos), attr(kMenuCombos), " %-16s%u OF %u", "SYSTEM COMBOS", set, static_cast<unsigned>(kPadActions));
    for (uint8_t i = 0; i < kPadProfiles; ++i) {
        const auto row = static_cast<uint8_t>(kMenuProfile + i);
        scr.putf(menu_line(row), attr(row), " PROFILE %u", i + 1u);
    }
    if (asking) {
        scr.hint("PRESS THE PAD BUTTON.\nESC: CANCEL.", kToolCyan);
        return;
    }
    const bool button = menu_ == kMenuSystem || menu_ == kMenuModifier;
    const char* what  = button ? "ENTER: SET. DEL: CLEAR." : menu_ == kMenuBack ? "ENTER: BACK." : "ENTER: OPEN.";
    scr.put(kToolHintLine, what, kToolCyan);
    if (note_ != nullptr) {
        scr.put(kToolHintLine + 1, note_, kToolGreen);
    } else {
        scr.put(kToolHintLine + 1, "LEFT/RIGHT: OTHER GAMEPAD.", kToolCyan);
    }
    const bool profile = menu_ >= kMenuProfile;
    render_saved(scr, profile ? "WIN+F4..F9: PROFILE IN USE." : "ALL SAVED.");
}

void PadEditor::render_controls(ToolScreen& scr, const PadLive& p) const {
    const uint8_t sys = shown_system(p).button;
    const uint8_t mod = shown_modifier(p);
    uint8_t r[kMaxRows];
    const uint32_t n = rows(p, r);
    char head[kToolTitleMax];
    std::snprintf(head, sizeof(head), "PROFILE %u  %s%s", profile_ + 1u, pad_kind_name(p.kind), dirty() ? " *" : "");
    scr.title(head);
    char mod_name[16];
    button_name(mod_name, sizeof(mod_name), mod, p.kind);
    // top_ держат go_to и клавиши.
    uint8_t top          = top_;
    const uint32_t vis   = list_window(n, kRowsLines, row_, top);
    const bool scroll    = vis < n;
    const uint32_t first = scroll ? 1u : 0u;
    if (scroll) {
        char mark[kToolTextCols + 1] = {};
        scroll_mark(mark, kToolTextCols, top != 0);
        scr.put(0, mark, kToolInk);
        scroll_mark(mark, kToolTextCols, top + vis < n);
        scr.put(kRowsLines - 1u, mark, kToolInk);
    }
    for (uint32_t i = top; i < top + vis; ++i) {
        const uint32_t line = first + (i - top);
        const uint8_t code  = r[i];
        uint8_t attr        = row_ == i ? kToolBar : kToolInk;
        // Органы с первой клетки: BACK и скорость - вровень с ними.
        if (code == kRowBack || code == kRowBlank) {
            scr.put(line, code == kRowBack ? kBack + 1 : "", attr);
            continue;
        }
        if (code == kRowSave || code == kRowLoad || code == kRowPreset) {
            scr.put(line, code == kRowSave ? "SAVE TO FILE" : code == kRowLoad ? "LOAD FROM FILE" : "DEFAULT PRESET", attr);
            continue;
        }
        if (code == kRowSpeed) {
            scr.putf(line, attr, "%-16s%d OF %u", "MOUSE SPEED", mouse_level(shown(p)), static_cast<unsigned>(kPadMouseSpeeds));
            continue;
        }
        if (is_group(code)) {
            // Строка группы - и шапка колонок: при прокрутке она видна у каждой группы.
            scr.putf(line, kToolCyan, "%-8.8s %-10s%s%.8s", group_name(static_cast<uint8_t>(code - kRowGroup), p.kind), "EVENT", mod != 0 ? "+" : "",
                     mod != 0 ? mod_name : "");
            continue;
        }
        render_control_row(scr, p, line, i, code, sys, mod);
    }
    render_controls_hint(scr, r[row_ < n ? row_ : kRowFirst], mod);
    render_saved(scr, "PAD BUTTON: FIND ITS ROW.");
}

// Строка органа code в строке экрана line (пункт i): имя и две ячейки;
// ячейка под курсором - в скобках.
void PadEditor::render_control_row(ToolScreen& scr, const PadLive& p, uint32_t line, uint32_t i, uint8_t code, uint8_t sys, uint8_t mod) const {
    char name[16];
    organ(code, p.kind, name, sizeof(name));
    char cell[2][20];
    for (uint8_t k = 0; k < 2; ++k) {
        char text[20] = "";
        if (code + 1u == sys || code + 1u == mod) {
            std::snprintf(text, sizeof(text), "%s", k != 0 ? "" : (code + 1u == sys ? "SYSTEM" : "MODIFIER"));
        } else if (k == 0 || mod != 0) {
            event_text(text, sizeof(text), targets(p, static_cast<uint8_t>(code | (k != 0 ? kRowShift : 0))), true);
        }
        const bool here = row_ == i && shift_column(mod) == k;
        std::snprintf(cell[k], sizeof(cell[k]), "%c%-*.*s%c", here ? '[' : ' ', static_cast<int>(kCellCols - 2u), static_cast<int>(kCellCols - 2u), text,
                      here ? ']' : ' ');
        if (here) scr.cursor(line, kNameCols + kCellCols * k, kCellCols);
    }
    uint8_t attr = row_ == i ? kToolBar : kToolInk;
    if (row_ != i && code < kPadControls && (last_pressed_ >> code & 1u) != 0) attr = kToolGreen;
    if (flash_ != 0 && flash_row_ == i) attr = kToolYellow;
    scr.putf(line, attr, "%-*.*s%s%s", static_cast<int>(kNameCols), static_cast<int>(kNameCols), name, cell[0], cell[1]);
}

// Подсказка к строке at под списком.
void PadEditor::render_controls_hint(ToolScreen& scr, uint8_t at, uint8_t mod) const {
    if (at == kRowSave || at == kRowLoad || at == kRowPreset) {
        scr.put(kToolHintLine,
                at == kRowSave   ? "ENTER: TO A .JMAP FILE."
                : at == kRowLoad ? "ENTER: FROM A .JMAP FILE."
                                 : "ENTER: BUILT-IN PROFILE.",
                kToolCyan);
        scr.put(kToolHintLine + 1, note_ != nullptr ? note_ : "ESC: BACK.", note_ != nullptr ? kToolGreen : kToolCyan);
    } else if (at == kRowSpeed || at == kRowBack) {
        scr.put(kToolHintLine, at == kRowBack ? "ENTER: BACK." : "LEFT/RIGHT: MOUSE SPEED.", kToolCyan);
        scr.put(kToolHintLine + 1, "ESC: BACK.", kToolCyan);
    } else {
        scr.put(kToolHintLine, mod != 0 ? "ENTER: EVENT. LEFT/RIGHT: +MOD." : "ENTER: EVENT. DEL: CLEAR.", kToolCyan);
        scr.put(kToolHintLine + 1, mod != 0 ? "A-Z, 0-9: KEY. DEL: CLEAR." : "A-Z, 0-9: KEY. ESC: BACK.", kToolCyan);
    }
}

// Окно события поверх списка: поля, занятость ячейки, APPLY и CANCEL.
void PadEditor::render_dialog(ToolScreen& scr, const PadLive& p) const {
    static constexpr const char* kFieldNames[FieldApply] = {"TYPE", "EVENT", "KEY 1", "KEY 2", "MODIFIER"};
    const Dialog& d                                      = dlg_;
    char lines[FieldCount + 1][kToolCols + 2u];
    uint32_t n   = 0;
    uint32_t sel = kToolNoCursor;
    char value[20];
    // Поля события.
    for (uint8_t f = 0; f < FieldApply; ++f) {
        if (!field_shown(p, f)) continue;
        if (d.field == f) sel = n;
        if (f == FieldType) {
            std::snprintf(value, sizeof(value), "%s", kTypes[d.type].name);
        } else if (f == FieldEvent) {
            std::snprintf(value, sizeof(value), "%s", kTypes[d.type].events[d.event].name);
        } else if (f == FieldModifier) {
            std::snprintf(value, sizeof(value), "%s", d.shift ? "[X]" : "[ ]");
        } else {
            std::snprintf(value, sizeof(value), "%s", pad_target_name(d.t[f - FieldKey1]));
        }
        std::snprintf(lines[n++], sizeof(lines[0]), "%-10s%s", kFieldNames[f], value);
    }
    // Высота окна постоянная: недостающие поля - пустые строки, COMBO,
    // APPLY и CANCEL всегда на своих местах.
    while (n < FieldApply) {
        lines[n++][0] = 0;
    }
    // COMBO: ячейка занята, если в ней другое событие.
    const uint8_t to    = dialog_target();
    const uint8_t* busy = targets(p, to);
    if (to != d.code && (busy[0] != kTargetNone || busy[1] != kTargetNone)) {
        event_text(value, sizeof(value), busy, true);
        std::snprintf(lines[n++], sizeof(lines[0]), "%-10sBUSY: %.8s", "COMBO", value); // коротко, до 8
    } else {
        std::snprintf(lines[n++], sizeof(lines[0]), "%-10sFREE", "COMBO");
    }
    for (uint8_t f = FieldApply; f < FieldCount; ++f) {
        if (d.field == f) sel = n;
        std::snprintf(lines[n++], sizeof(lines[0]), "%s", f == FieldApply ? "APPLY" : "CANCEL");
    }
    const uint32_t top = (kToolBodyLines - 4u - n) / 2u; // рамка, заголовок, черта, низ
    char name[16];
    control_name(name, sizeof(name), static_cast<uint8_t>(d.code & ~kRowShift), p.kind);
    scr.put(top, name);
    for (uint32_t i = 0; i < n; ++i) {
        scr.put(top + 1u + i, lines[i]);
    }
    scr.box(top, n, sel);
    scr.no_cursor();
    const bool key_row = d.field == FieldKey1 || d.field == FieldKey2;
    if (key_row) {
        scr.hint("A-Z, 0-9, LEFT/RIGHT: KEY.\nDEL: NO KEY.", kToolCyan);
    } else if (d.field == FieldApply || d.field == FieldCancel) {
        scr.hint("ENTER: DO IT.", kToolCyan);
    } else {
        scr.hint("LEFT/RIGHT: CHANGE.\nENTER: TO APPLY.", kToolCyan);
    }
}

void PadEditor::render_combos(ToolScreen& scr, const PadLive& p) const {
    const PadSystem sys = shown_system(p);
    char name[16];
    button_name(name, sizeof(name), sys.button, p.kind);
    scr.put(0, kBack, row_ == kComboBack ? kToolBar : kToolInk);
    if (sys.button != 0) {
        scr.putf(kTextLine, kToolInk, " COMBOS: %s + BUTTON", name);
    } else {
        scr.put(kTextLine, " COMBOS: NO SYSTEM BUTTON", kToolYellow);
    }
    const bool asking = wait_ == Wait::Button;
    scr.putf(kTextLine + 2, kToolCyan, " %-15s%s", "ACTION", "BUTTON");
    for (uint8_t a = 0; a < kPadActions; ++a) {
        const uint8_t row = combo_row(a);
        button_name(name, sizeof(name), sys.combo[a], p.kind);
        uint8_t attr = row_ == row ? kToolBar : kToolInk;
        if (flash_ != 0 && flash_row_ == row) attr = kToolYellow;
        scr.putf(kTextLine + 2 + row, attr, " %-15s%s", kActionNames[a], asking && row_ == row ? "?" : name);
    }
    if (asking) {
        scr.hint("PRESS THE PAD BUTTON.\nESC: CANCEL.", kToolCyan);
        return;
    }
    scr.hint("ENTER, THEN PAD BUTTON: SET.\nDEL: CLEAR. ESC: BACK.", kToolCyan);
    render_saved(scr, sys.button != 0 ? "ALL SAVED." : "SET SYSTEM BUTTON IN MENU.");
}

void PadEditor::render(ToolScreen& scr, const PadLive* live, uint32_t n) const {
    scr.clear();
    if (n == 0) {
        scr.put(0, kBack, kToolBar);
        scr.put(kTextLine, " NO GAMEPAD", kToolInk);
        scr.put(kTextLine + 1, " CONNECT A USB GAMEPAD.", kToolInk);
        scr.hint("TWO GAMEPADS WORK AT ONCE,\nA THIRD ONE IS NOT USED.", kToolCyan);
        return;
    }
    const PadLive& p = live[pad_ < n ? pad_ : 0];
    if (view_ == View::Controls) {
        render_controls(scr, p);
        if (wait_ == Wait::Dialog) render_dialog(scr, p);
    } else if (view_ == View::Combos) {
        render_combos(scr, p);
    } else {
        render_menu(scr, p, n);
    }
}

} // namespace setup::tools