// SPDX-License-Identifier: MIT
// Журнал сеанса хоста: связь за сессию.
//
// Строки журнала - в функциях SOUNDSINTH_NOINLINE: кадры session_orchestrator_run
// лежат под загрузкой трека, самым глубоким путём стека Core1 (4 КБ), и
// буферам печати в них не место.

#include <cinttypes>
#include <cstdio>

#include "platform/compiler.h"
#include "platform/log.h"

#include "machine/session/session_internal.h"

namespace machine {

// Сбои связи за сессию (приросты с kHcStart). Печатается и при нуле:
// "сбоев не было" отличается от "диагностика выключена". Раз на сессию: на
// конце плана, в отказе или, если сессию сменили раньше, на старте
// следующей.
SOUNDSINTH_NOINLINE void log_session_link(const protocol::HostProtocol::Counters& c, const char* when) {
    char sm[224];
    std::snprintf(sm, sizeof(sm),
                  "window check (%s): frame failures %" PRIu32 ", gave up %" PRIu32 ", unknown %" PRIu32 ", lost byte %" PRIu32 ", short done %" PRIu32
                  ", overflow data/done/arg %" PRIu32 "/%" PRIu32 "/%" PRIu32 ", events lost %" PRIu32 "\n",
                  when, c.naks, c.nak_giveups, c.unknown, c.data_short, c.short_done, c.data_overflow, c.done_overflow, c.arg_overflow, c.events_lost);
    debug_log(sm);
}

// Счётчики протокола за эту сессию: видно, не исчерпаны ли попытки.
// Двумя строками: в буфер debug_logf (192 Б) одна не влезает.
SOUNDSINTH_NOINLINE void log_failure_counters(const protocol::HostProtocol::Counters& c) {
    debug_logf("  protocol (session): not understood %" PRIu32 ", gave up %" PRIu32 ", unknown %" PRIu32 ", lost byte %" PRIu32 "\n", c.naks, c.nak_giveups,
               c.unknown, c.data_short);
    debug_logf("  protocol (session): short done %" PRIu32 ", arg/data/done overflows %" PRIu32 "/%" PRIu32 "/%" PRIu32 "\n", c.short_done, c.arg_overflow,
               c.data_overflow, c.done_overflow);
}

// Во флеше, а не в цикле Core1: в SRAM выбор строки стоил бы 12 байт.
SOUNDSINTH_NOINLINE void log_host_presence(bool here) {
    debug_log(here ? "prefetch: host is back, running\n" : "prefetch: waiting for the host (host outside the player)\n");
}

} // namespace machine
