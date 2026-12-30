// SPDX-License-Identifier: MIT
#include "ble_device.h"

#include <cstring>

namespace esp32bridge {

namespace {

constexpr uint16_t kInfoService = 0x180A, kHidService = 0x1812;
constexpr uint16_t kDeviceName = 0x2A00, kReportMap = 0x2A4B, kReport = 0x2A4D, kPnp = 0x2A50;
constexpr uint16_t kNotifyConfig = 0x2902, kReportReference = 0x2908;
constexpr uint8_t kInput = 1; // вид отчёта в Report Reference

BleDevice& of(void* self) {
    return *static_cast<BleDevice*>(self);
}

// Процедуры со списком зовут обработчик на каждый пункт и ещё раз в конце.
bool ended(const ble_gatt_error* e) {
    return e->status == BLE_HS_EDONE;
}

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

} // namespace

void BleDevice::connected(uint16_t connection, const ble_addr_t& address) {
    if (ble_addr_cmp(&address_, &address) != 0) forget();
    address_    = address;
    connection_ = connection;
    ready_      = false;
    held_       = false;
}

void BleDevice::forget() {
    address_   = {kNoAddress, {}};
    known_     = false;
    held_      = false;
    reports_n_ = 0;
    hid_from_ = hid_to_ = info_from_ = info_to_ = map_ = pnp_ = 0;
    descriptor_.clear();
    about_        = net::bridge::BtDeviceTell();
    about_.device = number_;
}

void BleDevice::encrypted() {
    next(known_ ? Step::Subscribe : Step::Mtu);
}

void BleDevice::run() {
    int error = 0;
    switch (step_) {
        case Step::Mtu:
            error = ble_gattc_exchange_mtu(connection_, on_mtu, this);
            break;
        case Step::Services:
            error = ble_gattc_disc_all_svcs(connection_, on_service, this);
            break;
        case Step::Characteristics:
            error = ble_gattc_disc_all_chrs(connection_, hid_from_, hid_to_, on_characteristic, this);
            break;
        case Step::Descriptors:
            if (at_ == reports_n_) return next(Step::References);
            if (reports_[at_].value == reports_[at_].end) return again();
            error = ble_gattc_disc_all_dscs(connection_, reports_[at_].value, reports_[at_].end, on_descriptor, this);
            break;
        case Step::References:
            if (at_ == reports_n_) return next(Step::Map);
            if (reports_[at_].reference == 0) return again();
            error = ble_gattc_read(connection_, reports_[at_].reference, on_reference, this);
            break;
        case Step::Map:
            if (map_ == 0) return fail(BLE_HS_ENOENT);
            error = ble_gattc_read_long(connection_, map_, 0, on_map, this);
            break;
        case Step::Name: {
            static const ble_uuid16_t name = BLE_UUID16_INIT(kDeviceName);
            error                          = ble_gattc_read_by_uuid(connection_, 1, 0xffff, &name.u, on_name, this);
            break;
        }
        case Step::PnpFind: {
            if (info_from_ == 0) return next(Step::Subscribe);
            static const ble_uuid16_t pnp = BLE_UUID16_INIT(kPnp);
            error                         = ble_gattc_disc_chrs_by_uuid(connection_, info_from_, info_to_, &pnp.u, on_pnp_found, this);
            break;
        }
        case Step::PnpRead:
            if (pnp_ == 0) return next(Step::Subscribe);
            error = ble_gattc_read(connection_, pnp_, on_pnp, this);
            break;
        case Step::Subscribe: {
            if (at_ == reports_n_) return next(Step::Done);
            if (reports_[at_].notify == 0) return again();
            static const uint8_t on[2] = {1, 0};
            error                      = ble_gattc_write_flat(connection_, reports_[at_].notify, on, sizeof(on), on_subscribed, this);
            break;
        }
        case Step::Done:
            known_ = ready_ = true;
            return host_.ready(host_.self, *this);
    }
    if (error != 0) fail(error);
}

int BleDevice::on_mtu(uint16_t, const ble_gatt_error*, uint16_t, void* self) {
    of(self).next(Step::Services); // отказ не важен: останется 23 байта
    return 0;
}

int BleDevice::on_service(uint16_t, const ble_gatt_error* e, const ble_gatt_svc* s, void* self) {
    BleDevice& d = of(self);
    if (e->status == 0) {
        const uint16_t id = ble_uuid_u16(&s->uuid.u);
        // Служб HID бывает несколько; берётся первая.
        if (id == kHidService && d.hid_from_ == 0) {
            d.hid_from_ = s->start_handle;
            d.hid_to_   = s->end_handle;
        } else if (id == kInfoService) {
            d.info_from_ = s->start_handle;
            d.info_to_   = s->end_handle;
        }
        return 0;
    }
    if (!ended(e)) {
        d.fail(e->status);
    } else if (d.hid_from_ == 0) {
        d.fail(BLE_HS_ENOENT);
    } else {
        d.next(Step::Characteristics);
    }
    return 0;
}

int BleDevice::on_characteristic(uint16_t, const ble_gatt_error* e, const ble_gatt_chr* c, void* self) {
    BleDevice& d = of(self);
    if (e->status == 0) {
        // Описатели прошлого отчёта кончаются перед этой характеристикой.
        if (d.reports_n_ != 0 && d.reports_[d.reports_n_ - 1u].end == 0) d.reports_[d.reports_n_ - 1u].end = static_cast<uint16_t>(c->def_handle - 1u);
        const uint16_t id = ble_uuid_u16(&c->uuid.u);
        if (id == kReportMap) d.map_ = c->val_handle;
        if (id == kReport && (c->properties & BLE_GATT_CHR_PROP_NOTIFY) != 0 && d.reports_n_ < kReports) {
            d.reports_[d.reports_n_]         = Report();
            d.reports_[d.reports_n_++].value = c->val_handle;
        }
        return 0;
    }
    if (!ended(e)) {
        d.fail(e->status);
        return 0;
    }
    if (d.reports_n_ != 0 && d.reports_[d.reports_n_ - 1u].end == 0) d.reports_[d.reports_n_ - 1u].end = d.hid_to_;
    d.next(Step::Descriptors);
    return 0;
}

int BleDevice::on_descriptor(uint16_t, const ble_gatt_error* e, uint16_t, const ble_gatt_dsc* x, void* self) {
    BleDevice& d = of(self);
    if (e->status == 0) {
        const uint16_t id = ble_uuid_u16(&x->uuid.u);
        if (id == kNotifyConfig) d.reports_[d.at_].notify = x->handle;
        if (id == kReportReference) d.reports_[d.at_].reference = x->handle;
        return 0;
    }
    if (ended(e)) {
        d.again();
    } else {
        d.fail(e->status);
    }
    return 0;
}

int BleDevice::on_reference(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self) {
    BleDevice& d = of(self);
    uint8_t v[2] = {};
    if (e->status != 0) {
        d.fail(e->status);
        return 0;
    }
    if (os_mbuf_copydata(a->om, 0, sizeof(v), v) == 0) {
        d.reports_[d.at_].id = v[0];
        if (v[1] != kInput) d.reports_[d.at_].notify = 0;
    }
    d.again();
    return 0;
}

int BleDevice::on_map(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self) {
    BleDevice& d = of(self);
    if (e->status == 0) {
        const uint32_t n = OS_MBUF_PKTLEN(a->om), was = static_cast<uint32_t>(d.descriptor_.size());
        if (was + n > kDescriptor) {
            d.fail(BLE_HS_EMSGSIZE);
            return BLE_HS_EMSGSIZE;
        }
        d.descriptor_.resize(was + n);
        os_mbuf_copydata(a->om, 0, static_cast<int>(n), d.descriptor_.data() + was);
        return 0;
    }
    if (ended(e)) {
        d.about_.bytes = static_cast<uint16_t>(d.descriptor_.size());
        d.next(Step::Name);
    } else if (d.descriptor_.size() <= kDescriptor) {
        d.fail(e->status);
    }
    return 0;
}

int BleDevice::on_name(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self) {
    BleDevice& d = of(self);
    if (e->status == 0) {
        const uint32_t most = sizeof(d.about_.name) - 1u, n = OS_MBUF_PKTLEN(a->om);
        os_mbuf_copydata(a->om, 0, static_cast<int>(n < most ? n : most), d.about_.name);
        return 0;
    }
    d.next(Step::PnpFind); // без имени можно
    return 0;
}

int BleDevice::on_pnp_found(uint16_t, const ble_gatt_error* e, const ble_gatt_chr* c, void* self) {
    BleDevice& d = of(self);
    if (e->status == 0) {
        d.pnp_ = c->val_handle;
        return 0;
    }
    d.next(Step::PnpRead);
    return 0;
}

int BleDevice::on_pnp(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self) {
    BleDevice& d = of(self);
    uint8_t v[7] = {}; // чей VID, VID, PID, версия
    if (e->status == 0 && os_mbuf_copydata(a->om, 0, sizeof(v), v) == 0) {
        d.about_.vid     = le16(v + 1);
        d.about_.pid     = le16(v + 3);
        d.about_.version = le16(v + 5);
    }
    d.next(Step::Subscribe);
    return 0;
}

int BleDevice::on_subscribed(uint16_t, const ble_gatt_error* e, ble_gatt_attr*, void* self) {
    if (e->status != 0) {
        of(self).fail(e->status);
    } else {
        of(self).again();
    }
    return 0;
}

uint32_t BleDevice::report(uint16_t handle, const os_mbuf* om, uint8_t* out, uint32_t cap) const {
    for (uint32_t i = 0; i < reports_n_; ++i) {
        const Report& r = reports_[i];
        if (r.value != handle) continue;
        uint32_t n = 0;
        out[n++]   = number_;
        if (r.id != 0) out[n++] = r.id;
        const uint32_t bytes = OS_MBUF_PKTLEN(om);
        if (n + bytes > cap || os_mbuf_copydata(om, 0, static_cast<int>(bytes), out + n) != 0) return 0;
        return n + bytes;
    }
    return 0;
}

} // namespace esp32bridge
