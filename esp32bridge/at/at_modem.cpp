// SPDX-License-Identifier: MIT
#include "at/at_modem.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>

namespace esp32bridge {

namespace {

constexpr uint32_t kBootMs    = 300;
constexpr uint32_t kJoinMs    = 15000; // AT+CWJAP без сети ждёт её столько
constexpr uint32_t kThroughMs = 20;    // тишина, после которой прозрачный кусок уходит
constexpr uint32_t kSegment   = 1460;  // наибольший +IPD и прозрачный кусок

constexpr char kVersion[] =
    "AT version:2.2.2.0(bridge - ESP8266 - Dec 27 2026 00:00:00)\r\nSDK version:v3.4\r\ncompile time:Dec 27 2026 00:00:00\r\nBin version:2.2.0(Picard)\r\n";

} // namespace

const AtModem::Command AtModem::kCommands[] = {
    {"GMR", &AtModem::do_gmr},
    {"RST", &AtModem::do_rst},
    {"RESTORE", &AtModem::do_rst},
    {"UART", &AtModem::do_uart},
    {"SYSSTORE", &AtModem::do_sysstore},
    {"SYSMSG", &AtModem::do_plain, "0"},
    {"SYSLOG", &AtModem::do_plain, "0"},
    {"SYSRAM", &AtModem::do_plain, "40000,30000"},
    {"SLEEP", &AtModem::do_plain, "0"},
    {"GSLP", &AtModem::do_plain},
    {"RFPOWER", &AtModem::do_plain, "78"},
    {"CWDHCP", &AtModem::do_plain, "3"},
    {"CWHOSTNAME", &AtModem::do_plain, "ESP8266"},
    {"CWRECONNCFG", &AtModem::do_plain, "1,0"},
    {"CIPSSLSIZE", &AtModem::do_plain, "4096"},
    {"CIPSSLCCONF", &AtModem::do_plain, "0,0"},
    {"CIPSSLCSNI", &AtModem::do_plain},
    {"CIPTCPOPT", &AtModem::do_plain},
    {"CIPRECONNINTV", &AtModem::do_plain, "1"},
    {"CWCOUNTRY", &AtModem::do_plain, "0,\"CN\",1,13"},
    {"CWLAPOPT", &AtModem::do_cwlapopt},
    {"CWSTATE", &AtModem::do_cwstate},
    {"CIPSTAMAC", &AtModem::do_mac},
    {"CIPAPMAC", &AtModem::do_mac},
    {"CIPDNS", &AtModem::do_cipdns},
    {"CWMODE", &AtModem::do_cwmode},
    {"CWJAP", &AtModem::do_cwjap},
    {"CWLAP", &AtModem::do_cwlap},
    {"CWQAP", &AtModem::do_cwqap},
    {"CWAUTOCONN", &AtModem::do_cwautoconn},
    {"CIPSTA", &AtModem::do_cipsta},
    {"CIFSR", &AtModem::do_cifsr},
    {"CIPMUX", &AtModem::do_cipmux},
    {"CIPSTART", &AtModem::do_cipstart},
    {"CIPSEND", &AtModem::do_cipsend},
    {"CIPSENDEX", &AtModem::do_cipsendex},
    {"CIPCLOSE", &AtModem::do_cipclose},
    {"CIPSTATUS", &AtModem::do_cipstatus},
    {"CIPSTATE", &AtModem::do_cipstate},
    {"CIPMODE", &AtModem::do_cipmode},
    {"CIPDINFO", &AtModem::do_cipdinfo},
    {"CIPSERVER", &AtModem::do_cipserver},
    {"CIPSERVERMAXCONN", &AtModem::do_cipservermaxconn},
    {"CIPSTO", &AtModem::do_cipsto},
    {"CIPRECVMODE", &AtModem::do_ciprecvmode},
    {"CIPRECVDATA", &AtModem::do_ciprecvdata},
    {"CIPRECVLEN", &AtModem::do_ciprecvlen},
    {"CIPDOMAIN", &AtModem::do_cipdomain},
    {"PING", &AtModem::do_ping},
    {"CIPSNTPCFG", &AtModem::do_sntpcfg},
    {"CIPSNTPTIME", &AtModem::do_sntptime},
    {"SYSTIMESTAMP", &AtModem::do_timestamp},
};

void AtModem::start(AtNet& net) {
    new (this) AtModem();
    net_    = &net;
    online_ = net.online();
    say("\r\nready\r\n");
}

// Ответы.

void AtModem::say(const char* s) {
    for (; *s != 0 && say_in_ - say_out_ < kSay; ++s) {
        say_[say_in_++ % kSay] = *s;
    }
}

void AtModem::refuse(const char* why) {
    say(why);
    say("\r\n");
    error();
}

void AtModem::sayf(const char* format, ...) {
    char s[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(s, sizeof(s), format, args);
    va_end(args);
    say(s);
}

void AtModem::link_line(uint32_t link, const char* what) {
    if (mux_ != 0) {
        sayf("%u,%s\r\n", static_cast<unsigned>(link), what);
    } else {
        sayf("%s\r\n", what);
    }
}

// Приём от программы.

uint32_t AtModem::receive(const uint8_t* p, uint32_t n) {
    uint32_t i = 0;
    for (; i < n; ++i) {
        const uint8_t b = p[i];
        if (mode_ == Mode::Boot) continue; // перезапуск: байты теряются
        if (mode_ == Mode::Through) {
            if (have_ == kSegment) through_send();
            if (have_ == kSegment) break;
            data_[have_++] = b;
            since_         = now_;
            ++burst_;
            continue;
        }
        if (mode_ == Mode::Data) {
            data_[have_++]  = b;
            const bool stop = ex_ && have_ >= 2 && b == '0' && data_[have_ - 2u] == '\\';
            if (stop) have_ -= 2;
            if (!stop && have_ < want_) continue;
            mode_ = Mode::Line;
            wait_ = Wait::Send;
            gone_ = 0;
            sayf("\r\nRecv %u bytes\r\n", static_cast<unsigned>(have_));
            flush_send();
            continue;
        }
        if (say_room() < kReplyRoom) break;
        since_ = now_;
        if (echo_) {
            // Эхо \r\n - \r\r\n, как у AT 1.x: библиотеки ищут ответ за ним.
            const char e[2] = {static_cast<char>(b), 0};
            say(b == '\n' ? "\r\n" : e);
        }
        if (b == '\n') {
            line();
        } else if (line_n_ + 1u < kLine) {
            line_[line_n_++] = static_cast<char>(b);
        } else {
            overlong_ = true;
        }
    }
    return i;
}

// Строка до \n. Пока прошлая команда не кончилась, модуль отвечает busy.
void AtModem::line() {
    uint32_t n = line_n_;
    line_n_    = 0;
    while (n != 0 && line_[n - 1u] == '\r') {
        --n;
    }
    line_[n]             = 0;
    const bool long_line = overlong_;
    overlong_            = false;
    if (n == 0) return;
    if (wait_ != Wait::None) {
        say("\r\nbusy p...\r\n");
        return;
    }
    if (long_line) return error();
    if (std::strcmp(line_, "AT") == 0) return ok();
    if (std::strcmp(line_, "ATE0") == 0 || std::strcmp(line_, "ATE1") == 0) {
        echo_ = line_[3] == '1';
        return ok();
    }
    if (std::strncmp(line_, "AT+", 3) != 0) return error();

    char* name = line_ + 3;
    char* end  = name;
    while ((*end >= 'A' && *end <= 'Z') || *end == '_') {
        ++end;
    }
    Ask ask    = Ask::Run;
    char* rest = end;
    if (end[0] == '?' && end[1] == 0) {
        ask = Ask::Query;
    } else if (end[0] == '=' && end[1] == '?' && end[2] == 0) {
        ask = Ask::Test;
    } else if (end[0] == '=') {
        ask  = Ask::Set;
        rest = end + 1;
    } else if (end[0] != 0) {
        return error();
    }
    *end  = 0;
    name_ = name;
    if (ask == Ask::Set && !split(rest)) return error();
    // Хвост _CUR и _DEF: настройки на этот запуск и во флеш - здесь одно.
    size_t bytes = static_cast<size_t>(end - name);
    if (bytes > 4 && (std::strcmp(end - 4, "_CUR") == 0 || std::strcmp(end - 4, "_DEF") == 0)) bytes -= 4;
    for (const Command& c : kCommands) {
        if (std::strlen(c.name) != bytes || std::memcmp(c.name, name, bytes) != 0) continue;
        if (ask == Ask::Test) return ok();
        answer_ = c.answer;
        return (this->*c.run)(ask);
    }
    error();
}

// Поля через запятую; в кавычках обратная черта снимает смысл со знака.
bool AtModem::split(char* s) {
    for (Arg& a : args_) {
        a = Arg();
    }
    for (uint32_t i = 0; i < kArgs; ++i) {
        Arg& a   = args_[i];
        a.quoted = *s == '"';
        if (a.quoted) ++s;
        a.text    = s;
        char* out = s;
        while (*s != 0 && *s != (a.quoted ? '"' : ',')) {
            if (*s == '\\' && s[1] != 0) ++s;
            *out++ = *s++;
        }
        if (a.quoted && *s++ != '"') return false;
        const char next = *s;
        a.given         = a.quoted || out != a.text;
        *out            = 0;
        if (next == 0) return true;
        if (next != ',') return false;
        ++s;
    }
    return false;
}

bool AtModem::number(uint32_t i, uint32_t least, uint32_t most, uint32_t& v) const {
    if (i >= kArgs || !args_[i].given || args_[i].quoted) return false;
    uint64_t n = 0;
    for (const char* s = args_[i].text; *s != 0; ++s) {
        if (*s < '0' || *s > '9') return false;
        n = n * 10u + static_cast<uint32_t>(*s - '0');
        if (n > most) return false;
    }
    if (n < least) return false;
    v = static_cast<uint32_t>(n);
    return true;
}

void AtModem::option(Ask ask, uint32_t most, uint32_t& v) {
    if (ask == Ask::Query) {
        sayf("+%s:%u\r\n", name_, static_cast<unsigned>(v));
        return ok();
    }
    if (ask != Ask::Set || !number(0, 0, most, v)) return error();
    ok();
}

// Основные.

void AtModem::reset() {
    for (uint32_t i = 0; i < kLinks; ++i) {
        drop(i, false);
    }
    if (server_ != 0) net_->listen(0);
    server_ = 0;
    wait_   = Wait::None;
    echo_   = true;
    left_ = online_ = false;
    cwmode_         = 1;
    mux_ = through_ = dinfo_ = passive_ = sntp_ = 0;
    server_most_                                = kLinks;
    lap_mask_                                   = kLapAll;
    ipd_left_ = head_at_ = head_n_ = have_ = want_ = 0;
    line_n_                                        = 0;
}

void AtModem::do_gmr(Ask ask) {
    if (ask != Ask::Run) return error();
    say(kVersion);
    ok();
}

void AtModem::do_rst(Ask ask) {
    if (ask != Ask::Run) return error();
    ok();
    reset();
    mode_     = Mode::Boot;
    asked_at_ = now_;
}

// Скорость порта у моста не нужна: значения хранятся и отдаются.
void AtModem::do_uart(Ask ask) {
    if (ask == Ask::Query) {
        sayf("+%s:%u,%u,%u,%u,%u\r\n", name_, static_cast<unsigned>(uart_[0]), static_cast<unsigned>(uart_[1]), static_cast<unsigned>(uart_[2]),
             static_cast<unsigned>(uart_[3]), static_cast<unsigned>(uart_[4]));
        return ok();
    }
    uint32_t v[5];
    if (ask != Ask::Set || !number(0, 80, 4500000, v[0]) || !number(1, 5, 8, v[1]) || !number(2, 1, 3, v[2]) || !number(3, 0, 2, v[3]) ||
        !number(4, 0, 3, v[4])) {
        return error();
    }
    std::memcpy(uart_, v, sizeof(uart_));
    ok();
}

void AtModem::do_sysstore(Ask ask) {
    option(ask, 1, store_);
}

// Настройки, которых у общей сети нет: согласиться и ничего не менять.
void AtModem::do_plain(Ask ask) {
    if (ask == Ask::Query) {
        if (answer_ == nullptr) return error();
        sayf("+%s:%s\r\n", name_, answer_);
    }
    ok();
}

// Wi-Fi.

void AtModem::do_cwmode(Ask ask) {
    const uint32_t was = cwmode_;
    option(ask, 3, cwmode_);
    const bool station = (cwmode_ & 1u) != 0;
    if (cwmode_ == was || station == ((was & 1u) != 0)) return;
    if (!station && online_) lost();
    if (!station) return;
    left_   = false;
    online_ = net_->online();
}

void AtModem::do_cwjap(Ask ask) {
    if (ask == Ask::Query) {
        if (!online_) {
            say("No AP\r\n");
            return ok();
        }
        const Station s = net_->station();
        sayf("+CWJAP:\"%s\",\"%s\",%u,%d,0,1,3,0,1\r\n", s.ssid, s.bssid, s.channel, s.rssi);
        return ok();
    }
    if ((cwmode_ & 1u) == 0 || (ask == Ask::Set && string(0) == nullptr)) return error();
    lost();
    left_     = false;
    wait_     = Wait::Join;
    asked_at_ = now_;
    if (net_->online()) joined();
}

void AtModem::joined() {
    if (online_ || left_ || (cwmode_ & 1u) == 0 || mode_ == Mode::Boot) return;
    online_ = true;
    if (mode_ == Mode::Line) connected_lines();
    if (wait_ != Wait::Join) return;
    wait_ = Wait::None;
    ok();
}

void AtModem::lost() {
    if (!online_) return;
    online_ = false;
    if (mode_ == Mode::Through) {
        mode_ = Mode::Line;
        have_ = 0;
        say("\r\n");
    }
    for (uint32_t i = 0; i < kLinks; ++i) {
        drop(i, true);
    }
    say("WIFI DISCONNECT\r\n");
}

void AtModem::do_cwqap(Ask ask) {
    if (ask != Ask::Run) return error();
    ok();
    lost();
    left_ = true;
}

void AtModem::do_cwlap(Ask ask) {
    if ((ask != Ask::Run && ask != Ask::Set) || (cwmode_ & 1u) == 0) return error();
    wait_ = Wait::Scan;
    net_->scan(ask == Ask::Set ? string(0) : nullptr);
}

// Поля - по маске CWLAPOPT, по порядку её битов.
void AtModem::scanned(const Heard& h) {
    if (wait_ != Wait::Scan || say_room() < kReplyRoom) return;
    char field[11][36];
    std::snprintf(field[0], sizeof(field[0]), "%u", h.ecn);
    std::snprintf(field[1], sizeof(field[1]), "\"%s\"", h.ssid);
    std::snprintf(field[2], sizeof(field[2]), "%d", h.rssi);
    std::snprintf(field[3], sizeof(field[3]), "\"%s\"", h.mac);
    std::snprintf(field[4], sizeof(field[4]), "%u", h.channel);
    std::snprintf(field[5], sizeof(field[5]), "-1"); // поправки частоты
    std::snprintf(field[6], sizeof(field[6]), "-1");
    std::snprintf(field[7], sizeof(field[7]), "%u", h.pairwise);
    std::snprintf(field[8], sizeof(field[8]), "%u", h.group);
    std::snprintf(field[9], sizeof(field[9]), "%u", h.bgn);
    std::snprintf(field[10], sizeof(field[10]), "%u", h.wps ? 1u : 0u);
    const char* before = "+CWLAP:(";
    for (uint32_t i = 0; i < 11u; ++i) {
        if ((lap_mask_ >> i & 1u) == 0) continue;
        say(before);
        say(field[i]);
        before = ",";
    }
    say(")\r\n");
}

void AtModem::do_cwlapopt(Ask ask) {
    uint32_t sort = 0, mask = 0;
    if (ask != Ask::Set || !number(0, 0, 1, sort) || !number(1, 1, 0xffff, mask) || (mask & kLapAll) == 0) return error();
    lap_mask_ = mask & kLapAll;
    ok();
}

void AtModem::scan_done(bool good) {
    if (wait_ != Wait::Scan) return;
    wait_ = Wait::None;
    good ? ok() : error();
}

void AtModem::do_cwautoconn(Ask ask) {
    option(ask, 1, autoconn_);
}

void AtModem::do_cipsta(Ask ask) {
    if (ask == Ask::Set) return ok(); // адрес общей сети не меняется
    if (ask != Ask::Query) return error();
    const Station s = online_ ? net_->station() : Station();
    sayf("+CIPSTA:ip:\"%s\"\r\n+CIPSTA:gateway:\"%s\"\r\n+CIPSTA:netmask:\"%s\"\r\n", s.ip, s.gate, s.mask);
    ok();
}

void AtModem::do_cwstate(Ask ask) {
    if (ask != Ask::Query) return error();
    const Station s = net_->station();
    sayf("+CWSTATE:%u,\"%s\"\r\n", online_ ? 2u : left_ ? 4u : 3u, online_ ? s.ssid : "");
    ok();
}

void AtModem::do_mac(Ask ask) {
    if (ask == Ask::Query) sayf("+%s:\"%s\"\r\n", name_, net_->station().mac);
    ok();
}

void AtModem::do_cipdns(Ask ask) {
    if (ask == Ask::Query) sayf("+%s:0,\"%s\"\r\n", name_, net_->station().dns);
    ok();
}

void AtModem::do_cifsr(Ask ask) {
    if (ask != Ask::Run) return error();
    const Station s = net_->station();
    sayf("+CIFSR:STAIP,\"%s\"\r\n+CIFSR:STAMAC,\"%s\"\r\n", online_ ? s.ip : "0.0.0.0", s.mac);
    ok();
}

// Соединения.

bool AtModem::any_open() const {
    for (const Link& l : links_) {
        if (l.life != Life::Free) return true;
    }
    return false;
}

bool AtModem::link_arg(uint32_t& at, uint32_t& link) const {
    link = 0;
    at   = mux_;
    return mux_ == 0 || number(0, 0, kLinks - 1u, link);
}

void AtModem::drop(uint32_t link, bool tell) {
    Link& l = links_[link];
    if (l.life == Life::Free) return;
    net_->close(link);
    if (ipd_link_ == link) ipd_link_ = kLinks;
    if (tell && l.life != Life::Opening) link_line(link, "CLOSED");
    l = Link();
}

void AtModem::do_cipmux(Ask ask) {
    uint32_t v = mux_;
    if (ask == Ask::Set && number(0, 0, 1, v)) {
        if (any_open()) return refuse("link is builded");
        if (v != 0 && through_ != 0) return refuse("IPMODE must be 0");
        if (v == 0 && server_ != 0) return refuse("CIPSERVER must be 0");
    }
    option(ask, 1, mux_);
}

void AtModem::do_cipmode(Ask ask) {
    uint32_t v = 0;
    if (ask == Ask::Set && mux_ != 0 && number(0, 1, 1, v)) return refuse("CIPMUX must be 0");
    option(ask, 1, through_);
}

void AtModem::do_cipdinfo(Ask ask) {
    option(ask, 1, dinfo_);
}
void AtModem::do_cipsto(Ask ask) {
    option(ask, 7200, timeout_);
}

void AtModem::do_cipstart(Ask ask) {
    uint32_t at = 0, link = 0, port = 0, local = 0, follow = 0;
    if (ask != Ask::Set || !link_arg(at, link)) return error();
    const char* const kind = string(at);
    const char* const host = string(at + 1u);
    if (kind == nullptr || host == nullptr || !number(at + 2u, 0, 65535, port)) return error();
    const bool udp = std::strcmp(kind, "UDP") == 0, ssl = std::strcmp(kind, "SSL") == 0;
    if (!udp && !ssl && std::strcmp(kind, "TCP") != 0) return error();
    if (udp && args_[at + 3u].given && !number(at + 3u, 0, 65535, local)) return error();
    if (udp && args_[at + 4u].given && !number(at + 4u, 0, 2, follow)) return error();
    if (!online_) {
        say("no ip\r\n");
        return error();
    }
    if (links_[link].life != Life::Free) {
        say("ALREADY CONNECTED\r\n");
        return error();
    }
    links_[link]      = Link();
    links_[link].life = Life::Opening;
    links_[link].kind = udp ? LinkKind::Udp : ssl ? LinkKind::Ssl : LinkKind::Tcp;
    link_             = link;
    wait_             = Wait::Open;
    net_->open(link, links_[link].kind, host, static_cast<uint16_t>(port), static_cast<uint16_t>(local), follow);
}

void AtModem::opened(uint32_t link, bool good) {
    if (link >= kLinks || links_[link].life != Life::Opening) return;
    links_[link].life = good ? Life::Open : Life::Free;
    if (mode_ == Mode::Through || wait_ != Wait::Open || link_ != link) return;
    wait_ = Wait::None;
    if (good) {
        link_line(link, "CONNECT");
        return ok();
    }
    link_line(link, "CLOSED");
    error();
}

void AtModem::closed(uint32_t link) {
    if (link < kLinks && links_[link].life == Life::Open) links_[link].life = Life::Closing;
}

int32_t AtModem::accepted() {
    uint32_t mine = 0;
    for (const Link& l : links_) {
        mine += l.server ? 1u : 0u;
    }
    if (mine >= server_most_) return -1;
    for (uint32_t i = 0; i < kLinks && mux_ != 0; ++i) {
        if (links_[i].life != Life::Free) continue;
        links_[i]        = Link();
        links_[i].life   = Life::Open;
        links_[i].server = true;
        link_line(i, "CONNECT");
        return static_cast<int32_t>(i);
    }
    return -1;
}

void AtModem::do_cipserver(Ask ask) {
    uint32_t on = 0, port = 333;
    if (ask == Ask::Query) {
        sayf("+CIPSERVER:%u\r\n", server_ != 0 ? 1u : 0u);
        return ok();
    }
    if (ask != Ask::Set || !number(0, 0, 1, on) || (on != 0 && mux_ == 0)) return error();
    if (on != 0 && args_[1].given && !number(1, 1, 65535, port)) return error();
    if ((on != 0) == (server_ != 0)) {
        say("no change\r\n");
        return ok();
    }
    server_ = on != 0 ? port : 0u;
    net_->listen(static_cast<uint16_t>(server_));
    ok();
}

void AtModem::do_cipservermaxconn(Ask ask) {
    uint32_t n = 0;
    if (ask == Ask::Set && (server_ != 0 || !number(0, 1, kLinks, n))) return error();
    option(ask, kLinks, server_most_);
}

void AtModem::do_cipclose(Ask ask) {
    uint32_t link = 0;
    if (mux_ != 0) {
        if (ask != Ask::Set || !number(0, 0, kLinks, link)) return error();
        if (link == kLinks) {
            for (uint32_t i = 0; i < kLinks; ++i) {
                drop(i, true);
            }
            return ok();
        }
    } else if (ask != Ask::Run) {
        return error();
    }
    if (links_[link].life == Life::Free) return error();
    drop(link, true);
    ok();
}

void AtModem::do_cipstatus(Ask ask) {
    if (ask != Ask::Run) return error();
    sayf("STATUS:%u\r\n", !online_ ? 5u : any_open() ? 3u : 2u);
    for (uint32_t i = 0; i < kLinks; ++i) {
        state_line(i, "CIPSTATUS");
    }
    ok();
}

void AtModem::do_cipstate(Ask ask) {
    if (ask != Ask::Query) return error();
    for (uint32_t i = 0; i < kLinks; ++i) {
        state_line(i, "CIPSTATE");
    }
    ok();
}

void AtModem::state_line(uint32_t link, const char* name) {
    const Link& l = links_[link];
    if (l.life == Life::Free || l.life == Life::Opening) return;
    char ip[16]   = {};
    uint16_t port = 0, local = 0;
    net_->remote(link, ip, port, local);
    sayf("+%s:%u,\"%s\",\"%s\",%u,%u,%u\r\n", name, static_cast<unsigned>(link),
         l.kind == LinkKind::Udp   ? "UDP"
         : l.kind == LinkKind::Ssl ? "SSL"
                                   : "TCP",
         ip, port, local, l.server ? 1u : 0u);
}

// Отправка.

void AtModem::do_cipsend(Ask ask) {
    uint32_t at = 0, link = 0, n = 0, port = 0;
    if (ask == Ask::Run) {
        if (through_ == 0 || links_[0].life != Life::Open) return error();
        link_ = have_ = burst_ = 0;
        ok();
        say("\r\n>");
        mode_ = Mode::Through;
        return;
    }
    if (ask != Ask::Set || !link_arg(at, link)) return error();
    if (links_[link].life != Life::Open) return refuse("link is not valid");
    if (!number(at, 1, kSendMost, n)) return error();
    if (links_[link].kind == LinkKind::Udp && args_[at + 1u].given) {
        const char* const host = string(at + 1u);
        if (host == nullptr || !number(at + 2u, 1, 65535, port)) return error();
        net_->aim(link, host, static_cast<uint16_t>(port));
    }
    link_ = link;
    want_ = n;
    have_ = 0;
    ex_   = false;
    ok();
    say("\r\n>");
    mode_ = Mode::Data;
}

void AtModem::do_cipsendex(Ask ask) {
    if (ask == Ask::Run) return error();
    do_cipsend(ask);
    ex_ = mode_ == Mode::Data;
}

void AtModem::flush_send() {
    const bool open = links_[link_].life == Life::Open;
    if (open && gone_ < have_) gone_ += net_->write(link_, data_ + gone_, have_ - gone_);
    if (open && gone_ < have_) return;
    wait_ = Wait::None;
    say(open ? "\r\nSEND OK\r\n" : "\r\nSEND FAIL\r\n");
}

void AtModem::through_send() {
    // Другая сторона закрыла: байты теряются, приём должен идти.
    const uint32_t n  = links_[0].life == Life::Open ? net_->write(0, data_, have_) : have_;
    have_            -= n;
    std::memmove(data_, data_ + n, have_);
}

void AtModem::tick(uint32_t now_ms) {
    now_ = now_ms;
    if (wait_ == Wait::Send) flush_send();
    if (mode_ == Mode::Boot && now_ - asked_at_ >= kBootMs) {
        // CWAUTOCONN=0 сеть не отнимает: её оставила прошлая программа.
        mode_ = Mode::Line;
        say("\r\nready\r\n");
        if (net_->online()) joined();
    }
    if (wait_ == Wait::Join && now_ - asked_at_ >= kJoinMs) {
        wait_ = Wait::None;
        say("+CWJAP:1\r\n");
        error();
    }
    // Выход из прозрачного режима, которого нет: программа перестраховалась.
    if (mode_ == Mode::Line && line_n_ == 3 && now_ - since_ >= kThroughMs && std::memcmp(line_, "+++", 3) == 0) line_n_ = 0;
    if (mode_ != Mode::Through || now_ - since_ < kThroughMs) return;
    // Три плюса отдельным куском - выход из прозрачного режима.
    if (burst_ == 3 && have_ >= 3 && std::memcmp(data_ + have_ - 3u, "+++", 3) == 0) {
        have_ -= 3;
        mode_  = Mode::Line;
    }
    burst_ = 0;
    through_send();
}

// Приём из сети.

void AtModem::do_ciprecvmode(Ask ask) {
    option(ask, 1, passive_);
}

void AtModem::do_ciprecvlen(Ask ask) {
    if (ask != Ask::Query) return error();
    uint32_t n[kLinks];
    for (uint32_t i = 0; i < kLinks; ++i) {
        n[i] = links_[i].life == Life::Free ? 0u : net_->waiting(i);
    }
    sayf("+CIPRECVLEN:%u,%u,%u,%u,%u\r\n", static_cast<unsigned>(n[0]), static_cast<unsigned>(n[1]), static_cast<unsigned>(n[2]), static_cast<unsigned>(n[3]),
         static_cast<unsigned>(n[4]));
    ok();
}

// Данные - до конца куска, OK - за ними.
void AtModem::do_ciprecvdata(Ask ask) {
    uint32_t at = 0, link = 0, n = 0;
    if (ask != Ask::Set || passive_ == 0 || !link_arg(at, link) || !number(at, 1, 0x7fffffff, n)) return error();
    const uint32_t have = links_[link].life == Life::Free ? 0u : net_->waiting(link);
    if (n > have) n = have;
    const uint32_t most = say_room() < kSegment + 128u ? say_room() - 128u : kSegment; // место под заголовок и OK
    if (n > most) n = most;
    if (n == 0) return error();
    char ip[16]   = {};
    uint16_t port = 0, local = 0;
    net_->remote(link, ip, port, local);
    if (dinfo_ != 0) {
        sayf("+CIPRECVDATA:%u,\"%s\",%u,", static_cast<unsigned>(n), ip, port);
    } else {
        sayf("+CIPRECVDATA:%u,", static_cast<unsigned>(n));
    }
    n = net_->read(link, data_, n);
    for (uint32_t i = 0; i < n; ++i) {
        say_[say_in_++ % kSay] = static_cast<char>(data_[i]);
    }
    links_[link].told = 0;
    ok();
}

// Очередное соединение с данными: заголовок +IPD; сами данные pull берёт
// прямо из сети, столько, сколько названо.
void AtModem::ipd() {
    for (uint32_t i = 0; i < kLinks; ++i) {
        const uint32_t link = (turn_ + i) % kLinks;
        Link& l             = links_[link];
        if (l.life != Life::Open && l.life != Life::Closing) continue;
        uint32_t n = net_->waiting(link);
        if (n == 0) {
            if (l.life == Life::Closing) drop(link, true);
            continue;
        }
        char id[4] = {}, from[32] = {};
        if (mux_ != 0) std::snprintf(id, sizeof(id), "%u,", static_cast<unsigned>(link));
        turn_ = link + 1u;
        if (passive_ != 0) {
            if (l.told == n) continue;
            const bool first = l.told == 0;
            l.told           = n;
            if (first) sayf("\r\n+IPD,%s%u\r\n", id, static_cast<unsigned>(n));
            continue;
        }
        if (n > kSegment) n = kSegment;
        if (dinfo_ != 0) {
            char ip[16]   = {};
            uint16_t port = 0, local = 0;
            net_->remote(link, ip, port, local);
            std::snprintf(from, sizeof(from), ",\"%s\",%u", ip, port);
        }
        head_at_  = 0;
        head_n_   = static_cast<uint32_t>(std::snprintf(head_, sizeof(head_), "\r\n+IPD,%s%u%s:", id, static_cast<unsigned>(n), from));
        ipd_left_ = n;
        ipd_link_ = link;
        return;
    }
}

uint32_t AtModem::pull(uint8_t* out, uint32_t cap) {
    uint32_t at = 0;
    while (at < cap) {
        if (head_at_ != head_n_) {
            out[at++] = static_cast<uint8_t>(head_[head_at_++]);
            continue;
        }
        if (ipd_left_ != 0) {
            uint32_t n = ipd_left_ < cap - at ? ipd_left_ : cap - at;
            // Соединение закрыто посреди куска - дополнить до названной длины,
            // иначе программа примет ответы за данные.
            if (ipd_link_ == kLinks) {
                std::memset(out + at, 0, n);
            } else {
                n = net_->read(ipd_link_, out + at, n);
            }
            if (n == 0) break;
            at        += n;
            ipd_left_ -= n;
            continue;
        }
        if (say_in_ != say_out_) {
            out[at++] = static_cast<uint8_t>(say_[say_out_++ % kSay]);
            continue;
        }
        if (mode_ == Mode::Through) {
            const uint32_t n  = links_[0].life == Life::Free ? 0u : net_->read(0, out + at, cap - at);
            at               += n;
            if (n != 0) continue;
            if (links_[0].life != Life::Closing) break;
            mode_ = Mode::Line;
            have_ = 0;
            say("\r\n");
            drop(0, true);
            continue;
        }
        // Между приглашением и данными отправки сеть молчит.
        if (mode_ != Mode::Line) break;
        ipd();
        if (ipd_left_ == 0 && say_in_ == say_out_) break;
    }
    return at;
}

// Имена и ping.

void AtModem::do_cipdomain(Ask ask) {
    const char* const host = ask == Ask::Set ? string(0) : nullptr;
    if (host == nullptr) return error();
    wait_ = Wait::Resolve;
    net_->resolve(host);
}

void AtModem::resolved(const char* ip) {
    if (wait_ != Wait::Resolve) return;
    wait_ = Wait::None;
    if (ip == nullptr) {
        say("DNS Fail\r\n");
        return error();
    }
    sayf("+CIPDOMAIN:%s\r\n", ip);
    ok();
}

void AtModem::do_ping(Ask ask) {
    const char* const host = ask == Ask::Set ? string(0) : nullptr;
    if (host == nullptr) return error();
    wait_ = Wait::Ping;
    net_->ping(host);
}

void AtModem::pinged(int32_t ms) {
    if (wait_ != Wait::Ping) return;
    wait_ = Wait::None;
    if (ms < 0) {
        say("+PING:TIMEOUT\r\n");
        return error();
    }
    sayf("+PING:%d\r\n", static_cast<int>(ms));
    ok();
}

// Время.

// Пояс: часы от -12 до 14 или ЧЧММ со знаком.
void AtModem::do_sntpcfg(Ask ask) {
    if (ask == Ask::Query) {
        if (sntp_ != 0) {
            sayf("+CIPSNTPCFG:1,%s,\"%s\"\r\n", zone_text_, time_server_);
        } else {
            say("+CIPSNTPCFG:0\r\n");
        }
        return ok();
    }
    uint32_t on = 0;
    if (ask != Ask::Set || !number(0, 0, 1, on)) return error();
    if (on != 0) {
        if (!args_[1].given || args_[1].quoted || std::strlen(args_[1].text) >= sizeof(zone_text_)) return error();
        char* end    = nullptr;
        const long z = std::strtol(args_[1].text, &end, 10);
        if (*end != 0 || z < -1200 || z > 1400) return error();
        zone_ = static_cast<int32_t>(z >= -12 && z <= 14 ? z * 60 : z / 100 * 60 + z % 100);
        std::snprintf(zone_text_, sizeof(zone_text_), "%s", args_[1].text);
        if (string(2) != nullptr) std::snprintf(time_server_, sizeof(time_server_), "%s", string(2));
        net_->sync_time(time_server_);
    }
    sntp_ = on;
    ok();
}

void AtModem::do_sntptime(Ask ask) {
    if (ask != Ask::Query) return error();
    const uint32_t utc   = sntp_ != 0 ? net_->time() : 0u;
    const std::time_t at = utc != 0 ? static_cast<std::time_t>(utc) + zone_ * 60 : 0;
    char s[32];
    std::strftime(s, sizeof(s), "%a %b %d %H:%M:%S %Y", std::gmtime(&at));
    sayf("+CIPSNTPTIME:%s\r\n", s);
    ok();
}

void AtModem::do_timestamp(Ask ask) {
    if (ask == Ask::Query) sayf("+SYSTIMESTAMP:%u\r\n", static_cast<unsigned>(net_->time()));
    ok();
}

} // namespace esp32bridge
