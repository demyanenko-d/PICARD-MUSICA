// SPDX-License-Identifier: MIT
// Терминал модуля Wi-Fi в конфигураторе. В этом режиме задача модуля к
// сети не подключается и занята только им. Состояние экрана лежит в
// кольце тела ответа: без сети оно свободно.

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>

#include "FreeRTOS.h"
#include "task.h"

#include "platform/boot_mode.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "setup/ui/tool_screen.h"
#include "setup/tools/tool_wifi.h"

#include "rtos/ticks.h"
#include "wifi/esp_link.h"
#include "wifi/esp_link_internal.h"

namespace rp2350::wifi {
namespace {

using namespace setup::ui;
using namespace setup::tools;

constexpr uint32_t kTickMs    = 5;
constexpr uint32_t kRedrawMs  = 50;
constexpr uint32_t kPollBytes = 64;

static_assert(sizeof(AtTerminal) <= kToolsRingBytes, "the AT terminal fits the tools ring");

AtTerminal* s_term = nullptr;
bool s_open        = false;
uint32_t s_drawn   = 0;

void term_draw(ToolScreen& scr) {
    // Открытие идёт секунды (подбор скорости модуля): за это время на Core1
    // могли закрыть терминал и открыть другой инструмент - его экран не
    // трогать.
    if (!tool_on_wifi_core(scr.tool())) return;
    s_term->render(scr);
    scr.publish();
    s_term->clean();
    s_drawn = platform::mono_ms();
}

// Загрузчик ПЗУ (GPIO0 у ESP8266 или GPIO9 у ESP32-C3 на земле при старте)
// на AT молчит, но отвечает на синхронизацию esptool: пакет SLIP, ответ
// начинается с C0 01 08. Скорость он подбирает по пакету; если подбор не
// вышел, слушает на скорости своего стартового сообщения - 74880 у ESP8266
// с кварцем 26 МГц. Ждёт команд до сброса модуля.
constexpr uint32_t kBaudRomMessage = 74880;
constexpr uint32_t kSyncReply      = 0xc00108; // C0 01 08
constexpr int kSyncTries           = 3;
constexpr uint32_t kSyncWaitMs     = 100;

bool rom_sync() {
    static constexpr uint8_t kSync[] = {0xc0, 0x00, 0x08, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x07, 0x12, 0x20, 0x55, 0x55, 0x55,
                                        0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
                                        0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0xc0};
    for (int attempt = 0; attempt < kSyncTries; ++attempt) {
        link_uart_drop();
        link_uart_put(kSync, sizeof(kSync));
        const uint32_t t0 = platform::mono_ms();
        uint32_t tail     = 0; // три последних байта
        while (platform::mono_ms() - t0 < kSyncWaitMs) {
            uint8_t b = 0;
            if (!link_uart_poll(b)) {
                vTaskDelay(ticks_for_us(500));
                continue;
            }
            tail = (tail << 8 | b) & 0xffffffu;
            if (tail == kSyncReply) return true;
        }
    }
    return false;
}

// Скорость, на которой ответил загрузчик; 0 - не ответил.
uint32_t rom_loader_baud() {
    for (const uint32_t baud : {kBaudBoot, kBaudRomMessage}) {
        link_uart_baud(baud);
        if (rom_sync()) return baud;
    }
    link_uart_baud(kBaudBoot);
    return 0;
}

void term_open(ToolScreen& scr) {
    AtTerminal& t = *s_term;
    t.reset();
    t.note("LOOKING FOR THE MODULE...", kToolCyan);
    term_draw(scr);
    // Загрузчик - первым: до него модулю ничего не шлётся, и мусор AT на
    // чужих скоростях не собьёт ему подбор скорости.
    const uint32_t rom  = rom_loader_baud();
    const uint32_t baud = rom != 0u ? 0u : link_at_probe();
    char line[kToolTextCols + 1];
    if (rom != 0u) {
        std::snprintf(line, sizeof(line), "ROM LOADER AT %u", static_cast<unsigned>(rom));
        t.status(line, kToolCyan);
    } else if (baud != 0) {
        std::snprintf(line, sizeof(line), "MODULE ANSWERS AT %u", static_cast<unsigned>(baud));
        t.status(line, kToolGreen);
        // Без эха: отправленное и так видно строкой выше ответа.
        static constexpr uint8_t kEchoOff[] = {'A', 'T', 'E', '0', '\r', '\n'};
        link_uart_put(kEchoOff, sizeof(kEchoOff));
        vTaskDelay(ticks_for_us(100000));
    } else {
        t.status("MODULE DOES NOT ANSWER", kToolAlert);
    }
    link_uart_drop();
    debug_logf("wifi tools: terminal, module at %" PRIu32 ", ROM loader at %" PRIu32 "\n", baud, rom);
    term_draw(scr);
}

void term_key(uint8_t k) {
    if (!s_term->key(k)) return;
    const char* cmd = s_term->command();
    link_uart_put(reinterpret_cast<const uint8_t*>(cmd), static_cast<uint32_t>(std::strlen(cmd)));
    static constexpr uint8_t kEol[] = {'\r', '\n'};
    link_uart_put(kEol, sizeof(kEol));
}

// Кольцо UART - до дна за виток: на 921600 модуль даёт 92 байта в мс, а
// виток раз в kTickMs.
void term_poll(ToolScreen& scr) {
    uint8_t buf[kPollBytes];
    uint32_t n;
    do {
        n = 0;
        while (n < kPollBytes && link_uart_poll(buf[n])) {
            ++n;
        }
        if (n != 0) s_term->feed(buf, n);
    } while (n == kPollBytes);
    if (s_term->dirty() && platform::mono_ms() - s_drawn >= kRedrawMs) term_draw(scr);
}

} // namespace

void esp_tools_task(void*) {
    uint32_t bytes      = 0;
    uint8_t* const ring = link_ring(bytes);
    uint8_t* const page = platform::config_rom_page();
    if (ring == nullptr || page == nullptr) {
        debug_logf("wifi tools: no room (ring %" PRIu32 " B), terminal off\n", bytes);
        park();
    }
    s_term = new (ring) AtTerminal();
    ToolScreen scr(page);
    for (;;) {
        vTaskDelay(ticks_for_us(kTickMs * 1000u));
        const ToolId tool = scr.tool();
        if (!tool_on_wifi_core(tool)) {
            s_open = false;
            continue;
        }
        uint8_t k = 0;
        while (scr.key(k, tool)) {
            if (k == kToolKeyOpen) {
                s_open = true;
                scr.state(ToolState::Ready);
                term_open(scr);
            } else if (k == kToolKeyClose) {
                s_open = false;
            } else if (s_open) {
                term_key(k);
            }
        }
        if (s_open) term_poll(scr);
    }
}

} // namespace rp2350::wifi
