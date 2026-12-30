// SPDX-License-Identifier: MIT
#pragma once

// Порт COM моста ESP32-C3 и часы для утилит ПК. Только Windows.

#include <algorithm>
#include <cstdint>
#include <string>

#include <windows.h>

#include "net/bridge/mux.h"

namespace bridge_pc {

using net::bridge::kFrameWire;

class Com {
public:
    bool open(const char* name) {
        port_ = CreateFileA((std::string("\\\\.\\") + name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (port_ == INVALID_HANDLE_VALUE) return false;
        // DTR и RTS сняты: их сочетания сбрасывают модуль.
        DCB dcb       = {};
        dcb.DCBlength = sizeof(dcb);
        GetCommState(port_, &dcb);
        dcb.BaudRate     = 115200;
        dcb.fBinary      = TRUE;
        dcb.ByteSize     = 8;
        dcb.fDtrControl  = DTR_CONTROL_DISABLE;
        dcb.fRtsControl  = RTS_CONTROL_DISABLE;
        dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = dcb.fOutX = dcb.fInX = FALSE;
        if (SetCommState(port_, &dcb) == 0) return false;
        // Чтение кончается, как только есть хоть байт.
        COMMTIMEOUTS t               = {};
        t.ReadIntervalTimeout        = MAXDWORD;
        t.ReadTotalTimeoutMultiplier = MAXDWORD;
        t.ReadTotalTimeoutConstant   = 50;
        SetCommTimeouts(port_, &t);
        SetupComm(port_, 65536, 65536);
        read_.hEvent  = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        write_.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        return true;
    }

    // Принятое с прошлого вызова; ждёт порт не дольше ms.
    uint32_t read(const uint8_t*& p, DWORD ms) {
        if (!reading_) {
            ResetEvent(read_.hEvent);
            if (ReadFile(port_, in_, sizeof(in_), nullptr, &read_) == 0 && GetLastError() != ERROR_IO_PENDING) return 0;
            reading_ = true;
        }
        const HANDLE both[2] = {read_.hEvent, write_.hEvent};
        WaitForMultipleObjects(writing_ ? 2 : 1, both, FALSE, ms);
        DWORD n = 0;
        if (GetOverlappedResult(port_, &read_, &n, FALSE) == 0) return 0;
        reading_ = false;
        p        = in_;
        return n;
    }

    bool idle() {
        DWORD n = 0;
        if (writing_ && GetOverlappedResult(port_, &write_, &n, FALSE) != 0) writing_ = false;
        return !writing_;
    }
    void write(const uint8_t* p, uint32_t n) {
        std::copy(p, p + n, out_);
        ResetEvent(write_.hEvent);
        writing_ = WriteFile(port_, out_, n, nullptr, &write_) != 0 || GetLastError() == ERROR_IO_PENDING;
    }

private:
    HANDLE port_      = INVALID_HANDLE_VALUE;
    OVERLAPPED read_  = {};
    OVERLAPPED write_ = {};
    bool reading_ = false, writing_ = false;
    uint8_t in_[16384];
    uint8_t out_[kFrameWire];
};

inline double now_us() {
    static const double tick = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1e6 / static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * tick;
}

} // namespace bridge_pc
