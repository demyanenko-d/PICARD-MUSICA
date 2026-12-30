// SPDX-License-Identifier: MIT
#include "ble.h"

#include <cstring>

#include "control.h"
#include "esp_timer.h"
#include "host/util/util.h"
#include "nimble/nimble_port_freertos.h"

extern "C" void ble_store_config_init(void);

namespace esp32bridge {

using namespace net::bridge;

namespace {

constexpr uint16_t kHidService = 0x1812;
constexpr uint16_t kHidLook    = 0x03C0 >> 6; // раздел HID в видах устройств
constexpr int32_t kTargetMs    = 15000;
constexpr uint32_t kRepeatMs   = 1000;

bool paired(const ble_addr_t& address) {
    ble_store_key_sec key     = {};
    ble_store_value_sec value = {};
    key.peer_addr             = address;
    return ble_store_read_peer_sec(&key, &value) == 0;
}

Ble* s_ble; // у обработчиков ble_hs_cfg своего параметра нет

} // namespace

void Ble::start(Control& control, Mux& mux, TaskHandle_t link) {
    s_ble     = this;
    control_  = &control;
    requests_ = xQueueCreate(8, sizeof(Request));
    hid_.start(mux, link);
    BleDevice::Host host;
    host.self  = this;
    host.ready = [](void* self, BleDevice& d) {
        static_cast<Ble*>(self)->tell_all(d);
        static_cast<Ble*>(self)->act();
    };
    host.failed = [](void* self, BleDevice& d, int error) {
        static_cast<Ble*>(self)->tell_state(d, BtLife::Failed, error);
        if (d.linked()) ble_gap_terminate(d.connection(), BLE_ERR_REM_USER_CONN_TERM);
    };
    for (uint32_t i = 0; i < kBtDevices; ++i) {
        devices_[i].start(host, static_cast<uint8_t>(i));
    }

    if (nimble_port_init() != ESP_OK) return;
    ble_npl_event_init(
        &wake_,
        [](ble_npl_event*) {
            for (Request r; xQueueReceive(s_ble->requests_, &r, 0) == pdTRUE;) {
                s_ble->handle(r);
            }
        },
        nullptr);
    ble_hs_cfg.sync_cb = [] {
        s_ble->synced_ = ble_hs_util_ensure_addr(0) == 0;
        s_ble->act();
    };
    ble_hs_cfg.reset_cb = [](int) {
        s_ble->synced_ = false;
        s_ble->busy_   = Busy::None;
    };
    // Сопряжение без кода: у модуля нет ни экрана, ни клавиш.
    ble_hs_cfg.sm_io_cap         = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding        = 1;
    ble_hs_cfg.sm_sc             = 1;
    ble_hs_cfg.sm_our_key_dist   = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb   = ble_store_util_status_rr;
    ble_store_config_init();
    nimble_port_freertos_init([](void*) {
        nimble_port_run();
        nimble_port_freertos_deinit();
    });
}

void Ble::ask(Ask what, uint8_t value, const uint8_t* address) {
    Request r = {what, value, {}};
    if (address != nullptr) {
        r.address.type = value;
        std::memcpy(r.address.val, address, sizeof(r.address.val));
    }
    xQueueSend(requests_, &r, 0);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &wake_);
}

// Дальше - задача NimBLE.

void Ble::handle(const Request& r) {
    if (r.what == Ask::BtList) {
        tell_known();
        return;
    }
    if (r.what == Ask::BtScan) scan_seconds_ = r.value;
    if (r.what == Ask::BtScan && r.value == 0 && busy_ != Busy::Scan) return control_->tell(Tell::BtScanned);
    if (r.what == Ask::BtConnect) {
        target_     = r.address;
        target_set_ = true;
        repaired_   = false;
    }
    if (r.what == Ask::BtDisconnect) {
        BleDevice* const d = by_address(r.address);
        if (d == nullptr) return;
        d->hold(true);
        if (d->linked()) ble_gap_terminate(d->connection(), BLE_ERR_REM_USER_CONN_TERM);
    }
    if (r.what == Ask::BtForget) {
        ble_gap_unpair(&r.address); // разрывает и связь
        if (BleDevice* const d = by_address(r.address); d != nullptr && !d->linked()) d->forget();
    }
    stop();
    act();
}

void Ble::stop() {
    if (busy_ == Busy::Scan) {
        ble_gap_disc_cancel();
        busy_ = Busy::None;
        control_->tell(Tell::BtScanned);
    } else if (busy_ != Busy::None) {
        ble_gap_conn_cancel(); // busy_ снимет событие
    }
}

void Ble::act() {
    if (!synced_ || busy_ != Busy::None) return;
    if (target_set_) {
        target_set_ = false;
        if (connect(&target_, kTargetMs)) busy_ = Busy::Target;
    } else if (scan_seconds_ != 0) {
        if (scan()) {
            busy_ = Busy::Scan;
        } else {
            control_->tell(Tell::BtScanned);
        }
        scan_seconds_ = 0;
    } else if (await_known()) {
        busy_ = Busy::Known;
    }
}

bool Ble::scan() {
    found_n_                = 0;
    uint8_t own             = 0;
    ble_gap_disc_params how = {};
    // Половина времени: вторая остаётся Wi-Fi.
    how.itvl   = BLE_GAP_SCAN_ITVL_MS(100);
    how.window = BLE_GAP_SCAN_WIN_MS(50);
    return ble_hs_id_infer_auto(0, &own) == 0 && ble_gap_disc(own, static_cast<int32_t>(scan_seconds_ * 1000u), &how, on_gap, this) == 0;
}

// Без адреса - любое устройство из списка знакомых.
bool Ble::connect(const ble_addr_t* address, int32_t ms) {
    uint8_t own             = 0;
    ble_gap_conn_params how = {};
    how.scan_itvl           = BLE_GAP_SCAN_ITVL_MS(100);
    how.scan_window         = BLE_GAP_SCAN_WIN_MS(address != nullptr ? 50 : 30);
    // Опрос раз в 7.5-15 мс; потом своё попросит устройство.
    how.itvl_min            = BLE_GAP_CONN_ITVL_MS(7.5);
    how.itvl_max            = BLE_GAP_CONN_ITVL_MS(15);
    how.supervision_timeout = BLE_GAP_SUPERVISION_TIMEOUT_MS(4000);
    return ble_hs_id_infer_auto(0, &own) == 0 && ble_gap_connect(own, address, ms, &how, on_gap, this) == 0;
}

bool Ble::await_known() {
    ble_addr_t known[kKnown], wait[kKnown];
    int n         = 0;
    uint8_t waits = 0;
    if (ble_store_util_bonded_peers(known, &n, kKnown) != 0) return false;
    for (int i = 0; i < n; ++i) {
        const BleDevice* const d = by_address(known[i]);
        if (d == nullptr || (!d->linked() && !d->held())) wait[waits++] = known[i];
    }
    return waits != 0 && ble_gap_wl_set(wait, waits) == 0 && connect(nullptr, BLE_HS_FOREVER);
}

int Ble::on_gap(ble_gap_event* event, void* self) {
    return static_cast<Ble*>(self)->gap(*event);
}

int Ble::gap(ble_gap_event& event) {
    switch (event.type) {
        case BLE_GAP_EVENT_DISC:
            found(event);
            break;
        case BLE_GAP_EVENT_DISC_COMPLETE:
            if (busy_ != Busy::Scan) break;
            busy_ = Busy::None;
            control_->tell(Tell::BtScanned);
            act();
            break;
        case BLE_GAP_EVENT_CONNECT: {
            const Busy was = busy_;
            busy_          = Busy::None;
            if (event.connect.status == 0) {
                linked(event.connect.conn_handle);
            } else if (was == Busy::Target && event.connect.status != BLE_HS_EAPP) {
                BtStateTell t;
                t.life         = BtLife::Failed;
                t.error        = static_cast<uint16_t>(event.connect.status);
                t.address_kind = target_.type;
                std::memcpy(t.address, target_.val, sizeof(t.address));
                control_->tell(t);
            }
            // Пока новое устройство разбирается, радио ничем не занимать.
            if (event.connect.status != 0) act();
            break;
        }
        case BLE_GAP_EVENT_DISCONNECT:
            if (BleDevice* const d = by_connection(event.disconnect.conn.conn_handle); d != nullptr) {
                if (d->ready()) tell_state(*d, BtLife::Lost, event.disconnect.reason);
                d->disconnected();
            }
            act();
            break;
        case BLE_GAP_EVENT_ENC_CHANGE: {
            BleDevice* const d = by_connection(event.enc_change.conn_handle);
            if (d == nullptr) break;
            if (event.enc_change.status == 0) {
                d->encrypted();
            } else if (!repaired_) {
                // Устройство забыло ключ: стереть свой и сопрячься заново.
                repaired_                = true;
                target_                  = d->address();
                target_set_              = true;
                const ble_addr_t address = d->address();
                ble_gap_unpair(&address);
            } else {
                tell_state(*d, BtLife::Failed, event.enc_change.status);
                ble_gap_terminate(event.enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
            break;
        }
        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            ble_gap_conn_desc c;
            if (ble_gap_conn_find(event.repeat_pairing.conn_handle, &c) == 0) ble_store_util_delete_peer(&c.peer_id_addr);
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        case BLE_GAP_EVENT_CONN_UPDATE:
            if (const BleDevice* const d = by_connection(event.conn_update.conn_handle); d != nullptr && d->ready()) tell_state(*d, BtLife::Ready, 0);
            break;
        case BLE_GAP_EVENT_NOTIFY_RX:
            if (const BleDevice* const d = by_connection(event.notify_rx.conn_handle); d != nullptr) {
                uint8_t report[HidQueue::kMost];
                const uint32_t n = d->report(event.notify_rx.attr_handle, event.notify_rx.om, report, sizeof(report));
                if (n != 0) hid_.push(report, n);
            }
            break;
        default:
            break;
    }
    return 0;
}

void Ble::linked(uint16_t connection) {
    ble_gap_conn_desc c;
    if (ble_gap_conn_find(connection, &c) != 0) return;
    // Своё место, свободное или место спящего.
    BleDevice* d = by_address(c.peer_id_addr);
    for (BleDevice& x : devices_) {
        if (d == nullptr && !x.used()) d = &x;
    }
    for (BleDevice& x : devices_) {
        if (d == nullptr && !x.linked()) d = &x;
    }
    if (d == nullptr) {
        ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    d->connected(connection, c.peer_id_addr);
    tell_state(*d, BtLife::Connecting, 0);
    if (const int error = ble_gap_security_initiate(connection); error != 0) {
        tell_state(*d, BtLife::Failed, error);
        ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
    }
}

void Ble::found(const ble_gap_event& event) {
    const ble_gap_disc_desc& d = event.disc;
    ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d.data, d.length_data) != 0) return;

    const uint32_t now = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    uint32_t i = 0, oldest = 0;
    while (i < found_n_ && std::memcmp(found_[i].tell.address, d.addr.val, sizeof(d.addr.val)) != 0) {
        if (now - found_[i].seen > now - found_[oldest].seen) oldest = i;
        ++i;
    }
    bool news = i == found_n_;
    if (i == kFound) i = oldest;
    BtFoundTell& t = found_[i].tell;
    if (news) {
        t              = BtFoundTell();
        t.address_kind = d.addr.type;
        t.paired       = paired(d.addr);
        std::memcpy(t.address, d.addr.val, sizeof(t.address));
        if (i == found_n_) ++found_n_;
    }
    found_[i].seen = now;
    t.rssi         = d.rssi;
    if (f.appearance_is_present && t.appearance != f.appearance) {
        t.appearance = f.appearance;
        news         = true;
    }
    bool hid = t.hid || (t.appearance >> 6) == kHidLook;
    for (uint32_t u = 0; u < f.num_uuids16; ++u) {
        hid |= ble_uuid_u16(&f.uuids16[u].u) == kHidService;
    }
    news  |= hid != t.hid;
    t.hid  = hid;
    if (f.name != nullptr && t.name[0] == 0 && f.name_len != 0) {
        std::memcpy(t.name, f.name, f.name_len < sizeof(t.name) - 1u ? f.name_len : sizeof(t.name) - 1u);
        news = true;
    }
    if (!news && now - found_[i].told < kRepeatMs) return;
    found_[i].told = now;
    control_->tell(t);
}

void Ble::tell_known() {
    ble_addr_t known[kKnown];
    int n = 0;
    ble_store_util_bonded_peers(known, &n, kKnown);
    for (int i = 0; i < n; ++i) {
        BtFoundTell t;
        t.address_kind = known[i].type;
        t.hid = t.paired = true;
        std::memcpy(t.address, known[i].val, sizeof(t.address));
        if (const BleDevice* const d = by_address(known[i]); d != nullptr) std::memcpy(t.name, d->about().name, sizeof(t.name) - 1u);
        control_->tell(t);
    }
    for (const BleDevice& d : devices_) {
        if (d.ready()) tell_all(d);
    }
}

void Ble::tell_state(const BleDevice& d, BtLife life, int error) {
    BtStateTell t;
    t.device       = d.number();
    t.life         = life;
    t.error        = static_cast<uint16_t>(error);
    t.address_kind = d.address().type;
    std::memcpy(t.address, d.address().val, sizeof(t.address));
    ble_gap_conn_desc c;
    if (d.linked() && ble_gap_conn_find(d.connection(), &c) == 0) {
        t.interval = c.conn_itvl;
        t.latency  = c.conn_latency;
    }
    control_->tell(t);
}

void Ble::tell_all(const BleDevice& d) {
    control_->tell(d.about());
    const std::vector<uint8_t>& all = d.descriptor();
    for (uint32_t at = 0; at < all.size(); at += BtDescriptorTell::kMost) {
        BtDescriptorTell t;
        t.device         = d.number();
        t.offset         = static_cast<uint16_t>(at);
        const uint32_t n = all.size() - at < BtDescriptorTell::kMost ? static_cast<uint32_t>(all.size()) - at : BtDescriptorTell::kMost;
        std::memcpy(t.data, all.data() + at, n);
        control_->send(&t, BtDescriptorTell::kHead + n);
    }
    tell_state(d, BtLife::Ready, 0);
}

BleDevice* Ble::by_connection(uint16_t connection) {
    for (BleDevice& d : devices_) {
        if (d.linked() && d.connection() == connection) return &d;
    }
    return nullptr;
}

BleDevice* Ble::by_address(const ble_addr_t& address) {
    for (BleDevice& d : devices_) {
        if (d.used() && ble_addr_cmp(&d.address(), &address) == 0) return &d;
    }
    return nullptr;
}

} // namespace esp32bridge
