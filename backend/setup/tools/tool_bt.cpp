// SPDX-License-Identifier: MIT
#include "setup/tools/tool_bt.h"

#include <cstdio>
#include <cstring>
#include <iterator>

#include "machine/config/config_service.h"

namespace setup::tools {

using namespace ui;
using platform::BtAdapter;
using platform::BtAttempt;
using platform::BtDevice;
using platform::BtFKeys;
using platform::BtKind;
using platform::BtPhase;
using platform::BtSaved;
using platform::BtState;

namespace {

const char* company_name(uint16_t id) {
    switch (id) {
        case 0x0002:
            return "INTEL";
        case 0x000a:
            return "CSR";
        case 0x000f:
            return "BROADCOM";
        case 0x001d:
            return "QUALCOMM";
        case 0x0046:
            return "MEDIATEK";
        case 0x005d:
            return "REALTEK";
        case 0x03e0:
            return "ACTIONS";
        case 0x08e7:
            return "BARROT";
        default:
            return "OTHER CHIP";
    }
}

const char* version_name(uint8_t v) {
    static constexpr const char* kNames[] = {"1.0", "1.1", "1.2", "2.0", "2.1", "3.0", "4.0", "4.1", "4.2", "5.0", "5.1", "5.2", "5.3", "5.4", "6.0"};
    return v < std::size(kNames) ? kNames[v] : "6+";
}

const char* kind_tag(BtKind k) {
    static constexpr const char* kTags[] = {"---", "KBD", "MOU", "K+M", "PAD", "HID"};
    return kTags[static_cast<uint8_t>(k)];
}

const char* kind_text(BtKind k) {
    static constexpr const char* kTexts[] = {"NOT FOR INPUT", "KEYBOARD", "MOUSE", "KEYBOARD+MOUSE", "GAMEPAD", "INPUT DEVICE"};
    return kTexts[static_cast<uint8_t>(k)];
}

// Имя - UTF-8: знак вне ASCII виден одним '?'. Без имени - адрес.
void device_name(char* out, uint32_t cols, const BtDevice& d) {
    uint32_t n = 0;
    for (const char* p = d.name; *p != 0 && n < cols; ++p) {
        const auto c = static_cast<uint8_t>(*p);
        if ((c & 0xc0u) != 0x80u) out[n++] = ascii_or_q(c);
    }
    out[n] = 0;
    if (n == 0) std::snprintf(out, cols + 1u, "%02X:%02X:%02X:%02X:%02X:%02X", d.addr[0], d.addr[1], d.addr[2], d.addr[3], d.addr[4], d.addr[5]);
}

constexpr uint32_t kDialogTop  = 0;
constexpr uint32_t kDialogCols = 24; // текста в окне
constexpr uint32_t kDialogRows = 5;  // сведений

const char* item_text(BtItem i, bool saved) {
    static constexpr const char* kTexts[] = {"CONNECT", "DISCONNECT", "SETUP F1-F12", "FORGET THE DEVICE", "BACK"};
    if (!saved) return i == BtItem::Connect ? "YES, CONNECT" : "NO";
    return kTexts[static_cast<uint8_t>(i)];
}

} // namespace

void bt_device_line(char* out, uint32_t cap, const BtDevice& d, bool connected) {
    constexpr uint32_t kNameCols = 17;
    char name[kNameCols + 1];
    device_name(name, d.name[0] != 0 ? kNameCols - 1u : kNameCols, d);
    char level[8] = "";
    if (connected) {
        std::snprintf(level, sizeof(level), "  ON");
    } else if (d.rssi != 0) {
        std::snprintf(level, sizeof(level), "%4d", d.rssi);
    }
    std::snprintf(out, cap, "%s %-17s %s%s", kind_tag(d.kind), name, d.le ? "LE" : "BT", level);
}

BtItems bt_dialog_items(BtKind kind, bool saved, bool connected) {
    if (!saved) return {{BtItem::Connect, BtItem::Back}, 2};
    if (!connected) return {{BtItem::Connect, BtItem::Forget, BtItem::Back}, 3};
    if (kind != BtKind::Keyboard && kind != BtKind::KeyboardMouse) return {{BtItem::Disconnect, BtItem::Forget, BtItem::Back}, 3};
    return {{BtItem::Disconnect, BtItem::FKeys, BtItem::Forget, BtItem::Back}, 4};
}

void bt_dialog(ToolScreen& scr, const BtDevice& d, bool saved, bool connected, uint8_t sel) {
    char name[kDialogCols + 1];
    device_name(name, kDialogCols, d);
    scr.put(kDialogTop, saved ? "SAVED DEVICE" : "CONNECT THIS DEVICE?");
    uint32_t y = kDialogTop + 1u;
    scr.put(y++, name);
    scr.putf(y++, kToolInk, "TYPE  %s", kind_text(d.kind));
    scr.putf(y++, kToolInk, "ADDR  %02X:%02X:%02X:%02X:%02X:%02X", d.addr[0], d.addr[1], d.addr[2], d.addr[3], d.addr[4], d.addr[5]);
    scr.putf(y++, kToolInk, "LINK  %s", d.le ? "BLUETOOTH LE" : "BLUETOOTH CLASSIC");
    if (saved) {
        scr.putf(y++, kToolInk, "STATE %s", connected ? "CONNECTED" : "NOT CONNECTED");
    } else {
        char level[12] = "UNKNOWN";
        if (d.rssi != 0) std::snprintf(level, sizeof(level), "%d DBM", d.rssi);
        if (d.le) {
            scr.putf(y++, kToolInk, "LEVEL %s", level);
        } else {
            scr.putf(y++, kToolInk, "LEVEL %-8s CL %06X", level, static_cast<unsigned>(d.cod));
        }
    }
    const BtItems items = bt_dialog_items(d.kind, saved, connected);
    scr.put(y++, "");
    for (uint32_t i = 0; i < items.count; ++i) {
        scr.put(y + i, item_text(items.item[i], saved));
    }
    scr.box(kDialogTop, kDialogRows + 1u + items.count, kDialogRows + 1u + sel);
    scr.no_cursor();
}

void bt_progress(ToolScreen& scr, const BtDevice& d, const BtAttempt& a) {
    static constexpr const char* kTitles[] = {"BLUETOOTH", "CONNECTING", "PAIRING", "PAIRING CODE", "READING THE DEVICE", "CONNECTED", "NOT CONNECTED"};
    static constexpr uint32_t kRows        = 6;
    char name[kDialogCols + 1];
    device_name(name, kDialogCols, d);
    char lines[kRows][kDialogCols + 1] = {};
    std::memcpy(lines[0], name, sizeof(name));
    const auto put = [&lines](uint32_t row, const char* text) { std::snprintf(lines[row], sizeof(lines[row]), "%s", text); };
    uint32_t sel   = kToolNoCursor;
    switch (a.phase) {
        case BtPhase::Passkey:
            put(2, "TYPE ON THIS KEYBOARD:");
            std::snprintf(lines[3], sizeof(lines[3]), "%0*u", a.digits, static_cast<unsigned>(a.passkey));
            put(4, "AND PRESS ENTER ON IT");
            sel = 3;
            break;
        case BtPhase::Done:
            put(2, "IT CONNECTS BY ITSELF.");
            put(3, "SAVE THE SETTINGS, ELSE");
            put(4, "IT IS LOST ON RESTART.");
            break;
        case BtPhase::Failed:
            for (uint32_t i = 0; i < kDialogCols && a.fault != nullptr && a.fault[i] != 0; ++i) {
                const char c = a.fault[i];
                lines[2][i]  = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
            }
            put(4, "PUT IT IN PAIRING MODE");
            put(5, a.again ? "AND PRESS ENTER." : "AND TRY AGAIN.");
            break;
        default:
            put(2, "PLEASE WAIT");
            break;
    }
    constexpr uint32_t kTop = 1;
    scr.put(kTop, kTitles[static_cast<uint8_t>(a.phase)]);
    for (uint32_t i = 0; i < kRows; ++i) {
        scr.put(kTop + 1u + i, lines[i]);
    }
    scr.box(kTop, kRows, sel);
    scr.no_cursor();
}

// Верхний ряд: какую клавишу нажать, и что уже известно: F4 - есть, -- -
// пропущена, .. - впереди.
void bt_fkeys_window(ToolScreen& scr, const BtDevice& d, const BtFKeys& f) {
    using platform::BtFKey;
    using platform::BtFKeyNote;
    using platform::kBtFKeys;
    constexpr uint32_t kTop  = 1;
    constexpr uint32_t kRows = 8;
    constexpr uint32_t kHalf = kBtFKeys / 2u;
    char name[kDialogCols + 1];
    device_name(name, kDialogCols, d);
    uint32_t y = kTop;
    scr.put(y++, item_text(BtItem::FKeys, true));
    scr.put(y++, name);
    scr.put(y++, "");
    if (f.at >= kBtFKeys) {
        scr.put(y++, "DONE. SAVE THE SETTINGS,");
        scr.put(y++, "ELSE IT IS LOST.");
    } else {
        scr.putf(y++, kToolInk, "PRESS THE KEY F%u", f.at + 1u);
        scr.put(y++, f.note == BtFKeyNote::Used ? "THIS KEY IS ALREADY USED" : f.note == BtFKeyNote::Ordinary ? "NOT THIS KEY OR SKIP IT" : "WITHOUT FN");
    }
    scr.put(y++, "");
    for (uint32_t half = 0; half < 2; ++half) {
        char line[kDialogCols + 1] = {};
        for (uint32_t i = 0; i < kHalf; ++i) {
            const uint32_t k = half * kHalf + i;
            char cell[5]     = "..";
            if (f.key[k] == BtFKey::Skipped) std::memcpy(cell, "--", 3);
            if (f.key[k] == BtFKey::Own || f.key[k] == BtFKey::Set) std::snprintf(cell, sizeof(cell), "F%u", static_cast<unsigned>(k + 1u) % 100u);
            std::snprintf(line + 4u * i, sizeof(line) - 4u * i, "%-4s", cell);
        }
        scr.put(y++, line);
    }
    scr.put(y, "");
    scr.box(kTop, kRows, f.at < kBtFKeys ? 2 : kToolNoCursor);
    scr.no_cursor();
}

void bt_adapter_lines(ToolScreen& scr, const BtAdapter& a) {
    switch (a.state) {
        case BtState::None:
            scr.put(0, "NO BLUETOOTH ADAPTER, TRY TO REPLUG IT", kToolYellow);
            return;
        case BtState::Starting:
            scr.putf(0, kToolInk, "ADAPTER %04X:%04X STARTING", a.vid, a.pid);
            return;
        case BtState::Silent:
            scr.putf(0, kToolAlert, "ADAPTER %04X:%04X IS SILENT", a.vid, a.pid);
            return;
        default:
            break;
    }
    scr.putf(0, kToolGreen, "%s, BLUETOOTH %s%s", company_name(a.company), version_name(a.version), a.classic && a.le ? "" : a.le ? ", LE ONLY" : ", NO LE");
}

bool BtTool::shown(uint32_t i, BtDevice& d) const {
    return platform::bt_device(i, d) && (all_ || d.kind != BtKind::Other);
}

// Сопряжённое в строке row; slot - его место.
bool BtTool::saved_at(uint32_t row, uint8_t& slot, BtSaved& s) const {
    for (uint32_t i = 0; i < platform::kBtSavedMax; ++i) {
        if (!platform::bt_saved(i, s) || row-- != 0) continue;
        slot = static_cast<uint8_t>(i);
        return true;
    }
    return false;
}

uint32_t BtTool::saved_count() const {
    BtSaved s;
    uint32_t n = 0;
    for (uint32_t i = 0; i < platform::kBtSavedMax; ++i) {
        n += platform::bt_saved(i, s) ? 1u : 0u;
    }
    return n;
}

void BtTool::draw_saved(ToolScreen& scr, const BtAdapter& a) {
    const uint32_t count = saved_count();
    if (row_ > count) row_ = static_cast<uint8_t>(count);
    scr.put(1, count != 0 ? "SAVED DEVICES:" : "NO SAVED DEVICES", kToolInk);
    BtSaved s;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t slot = 0;
        if (!saved_at(i, slot, s)) break;
        char line[kToolTextCols + 1];
        bt_device_line(line, sizeof(line), s.device, s.connected);
        scr.put(kBtListLine + i, line, i == row_ ? kToolBar : s.connected ? kToolGreen : kToolCyan);
    }
    const bool usable = a.state == BtState::Ready || a.state == BtState::Search;
    if (usable) scr.put(kToolBodyLines - 2u, "SEARCH FOR DEVICES", row_ == count ? kToolBar : kToolInk);
    if (a.state == BtState::None) {
        scr.hint("PLUG A USB BLUETOOTH ADAPTER\nINTO THE BOARD OR ITS HUB.");
    } else if (a.state == BtState::Silent) {
        scr.hint("PLUG THE ADAPTER OUT AND IN.");
    } else if (row_ < count) {
        scr.hint("ENTER - CONNECT, FORGET");
    } else {
        scr.hint("ENTER - SEARCH");
    }
    if (dirty_) scr.put(kToolHintLine + 2u, "SAVE THE SETTINGS TO KEEP", kToolYellow);
}

void BtTool::draw_search(ToolScreen& scr, const BtAdapter& a) {
    const uint32_t total = platform::bt_device_count();
    BtDevice d;
    uint32_t count = 0, input = 0, at = 0;
    bool sel_ok = false;
    for (uint32_t i = 0; i < total; ++i) {
        if (platform::bt_device(i, d) && d.kind != BtKind::Other) ++input;
        if (!shown(i, d)) continue;
        if (i == sel_) {
            at     = count;
            sel_ok = true;
        }
        ++count;
    }
    const bool searching = a.state == BtState::Search;
    if (searching) {
        scr.putf(1, kToolYellow, "SEARCHING, %u S", static_cast<unsigned>((platform::mono_ms() - found_ms_) / 1000u));
    } else {
        scr.putf(1, kToolInk, "FOUND %u, FOR INPUT %u", static_cast<unsigned>(total), static_cast<unsigned>(input));
    }
    // Окно списка: метки сверху и снизу, когда не влезло.
    const uint32_t vis = list_window(count, kBtListRows, at, top_);
    uint32_t y         = kBtListLine;
    if (count > kBtListRows) {
        if (top_ != 0) scr.put(y, "            ---");
        if (top_ + vis < count) scr.put(kToolBodyLines - 1u, "            ---");
        ++y;
    }
    uint32_t row = 0;
    for (uint32_t i = 0; i < total; ++i) {
        if (!shown(i, d)) continue;
        if (row >= top_ && row < top_ + vis) {
            char line[kToolTextCols + 1];
            bt_device_line(line, sizeof(line), d);
            scr.put(y + row - top_, line, sel_ok && i == sel_ ? kToolBar : d.kind != BtKind::Other ? kToolCyan : kToolInk);
        }
        ++row;
    }
    if (count == 0) {
        scr.put(kBtListLine, "PUT THE DEVICE IN PAIRING");
        scr.put(kBtListLine + 1u, searching ? "MODE AND WAIT" : "MODE AND SEARCH AGAIN");
    }
    scr.hint(count == 0 ? "" : "ENTER - CONNECT THE DEVICE");
    scr.put(kToolHintLine + 1u, searching ? "S - STOP THE SEARCH" : "S - SEARCH AGAIN");
    scr.put(kToolHintLine + 2u, all_ ? "A - ONLY INPUT, ESC - BACK" : "A - SHOW ALL, ESC - BACK");
}

void BtTool::draw(ToolScreen& scr) {
    const BtAdapter a = platform::bt_adapter();
    if (a.state != BtState::Ready && a.state != BtState::Search) {
        // Номер найденного в списке сопряжённых - другое устройство.
        if (view_ == View::Search && window_ == Window::Device) window_ = Window::None;
        view_ = View::Saved;
    }
    scr.clear();
    if (window_ == Window::None) {
        bt_adapter_lines(scr, a);
        view_ == View::Search ? draw_search(scr, a) : draw_saved(scr, a);
    } else if (window_ == Window::Progress) {
        const BtAttempt t = platform::bt_attempt();
        bt_progress(scr, device_, t);
        scr.hint(t.again ? "ENTER - PAIR AGAIN, ESC - BACK" : t.phase == BtPhase::Done || t.phase == BtPhase::Failed ? "ENTER - OK" : "ESC - CANCEL");
    } else if (window_ == Window::FKeys) {
        const platform::BtFKeys f = platform::bt_fkeys();
        bt_fkeys_window(scr, device_, f);
        scr.hint(f.at < platform::kBtFKeys ? "SPACE - SKIP, ESC - CANCEL" : "ENTER - OK");
    } else {
        BtSaved s{};
        const bool saved = view_ == View::Saved;
        if (saved) platform::bt_saved(slot_, s);
        bt_dialog(scr, device_, saved, s.connected, item_);
        scr.hint("ENTER - CHOOSE, ESC - BACK");
    }
    // ESC вне первого экрана - шаг назад, а не закрытие.
    scr.state(window_ != Window::None || view_ == View::Search ? ToolState::Busy : ToolState::Ready);
}

void BtTool::start_search() {
    if (!platform::bt_search()) return;
    found_ms_ = platform::mono_ms();
    sel_ = top_ = 0;
    view_       = View::Search;
}

void BtTool::list_key(uint8_t k) {
    const bool up = k == kToolKeyUp;
    if (view_ == View::Saved) {
        if (up || k == kToolKeyDown) row_ = list_move(row_, saved_count() + 1u, up ? -1 : 1);
        if (k != kToolKeyEnter) return;
        BtSaved s;
        if (!saved_at(row_, slot_, s)) {
            start_search();
            return;
        }
        device_ = s.device;
        item_   = 0;
        window_ = Window::Device;
        return;
    }
    BtDevice d;
    if (k == kToolKeyEsc || k == kToolKeyDel) {
        platform::bt_search_stop();
        view_ = View::Saved;
    } else if (k == 's' || k == 'S') {
        if (platform::bt_adapter().state == BtState::Search) {
            platform::bt_search_stop();
        } else {
            start_search();
        }
    } else if (k == 'a' || k == 'A') {
        all_ = !all_;
        top_ = 0;
    } else if (k == kToolKeyEnter) {
        if (!shown(sel_, d)) return;
        platform::bt_search_stop();
        device_ = d;
        slot_   = sel_;
        item_   = 0;
        window_ = Window::Device;
    } else if (up || k == kToolKeyDown) {
        const uint8_t n = static_cast<uint8_t>(platform::bt_device_count());
        // Выбранное скрыто фильтром или списка ещё не было - к первому видимому.
        const int from = shown(sel_, d) ? sel_ : -1;
        const int to   = list_find(from, n, up && from >= 0 ? -1 : 1, [&](uint8_t i) { return shown(i, d); });
        if (to >= 0) sel_ = static_cast<uint8_t>(to);
    }
}

// Запись сопряжённых другая: в настройки - живая у хоста.
void BtTool::changed() {
    dirty_ = true;
    machine::config::bt_edit_set(platform::bt_saved_store());
}

// Пункт окна устройства.
void BtTool::act(BtItem item) {
    window_ = Window::None;
    switch (item) {
        case BtItem::Connect:
            if (view_ == View::Search ? platform::bt_connect(slot_) : platform::bt_saved_connect(slot_)) window_ = Window::Progress;
            break;
        case BtItem::Disconnect:
            platform::bt_saved_disconnect(slot_);
            break;
        case BtItem::FKeys:
            if (platform::bt_fkeys_start(slot_)) window_ = Window::FKeys;
            break;
        case BtItem::Forget:
            platform::bt_saved_forget(slot_);
            changed();
            break;
        default:
            break;
    }
}

void BtTool::fkeys_key(uint8_t k) {
    const bool over = platform::bt_fkeys().at >= platform::kBtFKeys;
    if (k == ' ' && !over) {
        platform::bt_fkeys_skip();
        if (platform::bt_fkeys().at >= platform::kBtFKeys) changed();
    } else if (k == kToolKeyEsc || k == kToolKeyDel || (over && k == kToolKeyEnter)) {
        platform::bt_fkeys_stop();
        window_ = Window::None;
    }
}

void BtTool::window_key(uint8_t k) {
    const bool back = k == kToolKeyEsc || k == kToolKeyDel;
    if (window_ == Window::Progress) {
        const BtAttempt t   = platform::bt_attempt();
        const BtPhase phase = t.phase;
        if (t.again && k == kToolKeyEnter) {
            platform::bt_pair_again();
            return;
        }
        const bool over = phase == BtPhase::Done || phase == BtPhase::Failed || phase == BtPhase::None;
        if (!back && !(over && k == kToolKeyEnter)) return;
        if (!over) platform::bt_cancel();
        window_ = Window::None;
        if (phase == BtPhase::Done) view_ = View::Saved;
        return;
    }
    if (window_ == Window::FKeys) {
        fkeys_key(k);
        return;
    }
    BtSaved s{};
    const bool saved = view_ == View::Saved;
    if (saved) platform::bt_saved(slot_, s);
    const BtItems items = bt_dialog_items(device_.kind, saved, s.connected);
    if (item_ >= items.count) item_ = 0; // устройство ушло, пока окно открыто
    if (k == kToolKeyUp || k == kToolKeyDown) {
        item_ = list_move(item_, items.count, k == kToolKeyUp ? -1 : 1);
    } else if (k == kToolKeyEnter) {
        act(items.item[item_]);
    } else if (!saved && (k == 'y' || k == 'Y')) {
        act(BtItem::Connect);
    } else if (back || (!saved && (k == 'n' || k == 'N'))) {
        window_ = Window::None;
    }
}

void BtTool::open(ToolScreen& scr) {
    view_   = View::Saved;
    window_ = Window::None;
    row_    = 0;
    draw(scr);
}

void BtTool::stop() {
    platform::bt_search_stop();
    platform::bt_fkeys_stop();
    const BtPhase phase = platform::bt_attempt().phase;
    if (phase != BtPhase::Done && phase != BtPhase::Failed) platform::bt_cancel();
}

void BtTool::key(ToolScreen& scr, uint8_t k) {
    if (window_ != Window::None) {
        window_key(k);
    } else if (k == kToolKeyDel && view_ == View::Saved) {
        scr.state(ToolState::Closed); // забой - назад, как ESC
        scr.publish();
        return;
    } else {
        list_key(k);
    }
    draw(scr);
    scr.publish();
}

// Идёт поиск или подключение - экран живой; иначе - по смене состояния.
void BtTool::step(ToolScreen& scr) {
    const BtState state = platform::bt_adapter().state;
    const BtPhase phase = platform::bt_attempt().phase;
    uint32_t seen       = static_cast<uint32_t>(state) | static_cast<uint32_t>(phase) << 4;
    BtSaved s;
    for (uint32_t i = 0; i < platform::kBtSavedMax; ++i) {
        if (platform::bt_saved(i, s)) seen |= (s.connected ? 3u : 1u) << (8u + 2u * i);
    }
    if (window_ == Window::FKeys) {
        const platform::BtFKeys f  = platform::bt_fkeys();
        seen                      |= static_cast<uint32_t>(f.at) << 24 | static_cast<uint32_t>(f.note) << 28;
        if (!f.active) window_ = Window::None; // клавиатура отключилась
    }
    const bool fresh = seen != seen_;
    if (!fresh && state != BtState::Search) return;
    if (!tool_due(drawn_ms_, 300, fresh)) return;
    const bool paired = phase == BtPhase::Done && window_ == Window::Progress && platform::bt_attempt().pairs;
    const bool keys   = window_ == Window::FKeys && platform::bt_fkeys().at >= platform::kBtFKeys;
    if (fresh && (paired || keys)) changed();
    seen_ = seen;
    draw(scr);
    scr.publish();
}

} // namespace setup::tools
