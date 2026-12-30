// SPDX-License-Identifier: MIT
#pragma once

// soundsinth::io::ByteSource поверх протокола с хостом. service - функция вызывающего, продвигает
// протокол на шаг (на плате заодно обслуживает карту); колбэки протокола
// зовутся из неё, новый запрос куска из них делать нельзя.
// Окно одно, 4096 байт, в буфере приёма протокола без копии: хост пишет в порт
// данных только по запросу платы, новый запрос делает этот класс.

#include <cstdint>

#include "util/service.h"

#include "core/io/byte_source.h"
#include "machine/events.h"
#include "machine/protocol/host_protocol.h"

namespace machine::protocol {

class BusByteSource {
public:
    // service/service_user - вызывается в цикле ожидания ответа, должен
    // продвинуть протокол хотя бы на шаг и вернуться, не блокируя.
    // gone_seen - g_host_gone на START: программа, исчезнувшая с тех пор, окон
    // не отдаст.
    BusByteSource(HostProtocol& protocol, uint32_t file_length, util::ServiceFn service, void* service_user,
                  uint32_t gone_seen = g_host_gone.load(std::memory_order_relaxed))
        : protocol_(protocol)
        , file_length_(file_length)
        , service_(service)
        , service_user_(service_user)
        , gone_seen_(gone_seen) {}

    soundsinth::io::ByteSource as_byte_source() { return soundsinth::io::ByteSource{this, &read_fn, &seek_fn, &size_fn}; }

    // Передаётся владельцем колбэков протокола (набор Callbacks один на весь
    // протокол, BusByteSource сам их не регистрирует).
    void on_reset() { aborted_ = true; }

    bool aborted() const { return aborted_; }
    // Тот же признак - для плеера, который читает источник.
    const bool* aborted_flag() const { return &aborted_; }

    // Сколько раз окно не накрыло запрошенное место. Выход оттуда даёт
    // короткое чтение молча, и без этого числа "хост сдался" не отличить
    // от "хост отдал не то окно": кадр подтверждения несёт только длину,
    // смещения в нём нет.
    uint32_t window_missed() const { return window_missed_; }

private:
    static uint32_t read_fn(void* self, void* dst, uint32_t n);
    static bool seek_fn(void* self, uint32_t offset);
    static uint32_t size_fn(void* self);

    // Запрашивает окно [offset, offset+n) и крутит service_ до ответа или aborted_.
    // Своих повторов нет: повторяет протокол по NAK; данные окна не проверяются.
    // Сдался или сброс - окно пустое.
    void request_window(uint32_t offset, uint32_t n);

    // Окно - байты в буфере приёма протокола, без копии. Годно до следующего
    // request_file_chunk(), который делает только request_window, сперва
    // обнулив window_len_.
    const uint8_t* window_ = nullptr;
    uint32_t window_base_  = 0;
    uint32_t window_len_   = 0;

    HostProtocol& protocol_;
    uint32_t file_length_;
    util::ServiceFn service_;
    void* service_user_;
    uint32_t gone_seen_;

    uint32_t pos_           = 0;
    uint32_t window_missed_ = 0;

    // Пишут on_reset (из poll() внутри service_) и request_window - один поток Core1.
    bool aborted_ = false;
};

} // namespace machine::protocol
