// SPDX-License-Identifier: MIT
#pragma once

// Виртуальный ESP8266: то, что программа машины видит за портом 16550.
// Сеть у модуля общая с платой, программы её не меняют: AT+RST, AT+CWMODE,
// AT+CWQAP и AT+CWJAP действуют только на виртуальный модуль. AT+CWJAP с любым
// именем входит в общую сеть.
//
// Квитирование: pull отдаёт байты, только когда их просят. Не просят (RTS
// снят, буфер платы полон) - сокет не читается, сервер ждёт. Байты сети
// здесь не копятся.
//
// Форматы ответов - project_docs/esp8266_at.md; там же, что сверено с
// настоящим модулем, а что нет.

#include <cstdint>

#include "at/at_net.h"

namespace esp32bridge {

class AtModem {
public:
    static constexpr uint32_t kLinks    = 5;
    static constexpr uint32_t kSendMost = 2048;

    void start(AtNet& net);
    // Байты программы; возвращает, сколько взято. Меньше n - ответы ещё не
    // забраны, остаток подать снова.
    uint32_t receive(const uint8_t* p, uint32_t n);
    // Байты для программы.
    uint32_t pull(uint8_t* out, uint32_t cap);
    void tick(uint32_t now_ms);

    // События сети.
    void joined(); // сеть есть
    void lost();   // сеть пропала
    void scanned(const Heard& heard);
    void scan_done(bool good);
    // Поместится ли ещё одна сеть: без места scanned её пропускает.
    bool scan_room() const { return wait_ != Wait::Scan || say_room() >= kReplyRoom; }
    void opened(uint32_t link, bool ok);
    void closed(uint32_t link);    // закрыла другая сторона
    int32_t accepted();            // номер соединения серверу или -1
    void resolved(const char* ip); // nullptr - имени нет
    void pinged(int32_t ms);       // меньше 0 - ответа нет

private:
    static constexpr uint32_t kLine = 512, kSay = 2048, kArgs = 10;
    static constexpr uint32_t kLapAll    = 0x7ff;
    static constexpr uint32_t kReplyRoom = 512; // наибольший ответ одной команды

    enum class Mode : uint8_t { Line, Data, Through, Boot };
    enum class Wait : uint8_t { None, Join, Scan, Open, Send, Resolve, Ping };
    enum class Ask : uint8_t { Run, Query, Test, Set };
    enum class Life : uint8_t { Free, Opening, Open, Closing }; // Closing - дочитать и сказать CLOSED

    struct Arg {
        char* text  = nullptr;
        bool given  = false;
        bool quoted = false;
    };
    struct Link {
        Life life     = Life::Free;
        LinkKind kind = LinkKind::Tcp;
        bool server   = false;
        uint32_t told = 0; // байт, о которых сказано в пассивном приёме
    };
    struct Command {
        const char* name;
        void (AtModem::*run)(Ask);
        const char* answer = nullptr; // do_plain: ответ на запрос
    };
    static const Command kCommands[];

    void say(const char* s);
    void sayf(const char* format, ...);
    void ok() { say("\r\nOK\r\n"); }
    void error() { say("\r\nERROR\r\n"); }
    void refuse(const char* why);
    uint32_t say_room() const { return kSay - (say_in_ - say_out_); }

    void line();
    bool split(char* s);
    bool number(uint32_t i, uint32_t least, uint32_t most, uint32_t& v) const;
    const char* string(uint32_t i) const { return i < kArgs && args_[i].given && args_[i].quoted ? args_[i].text : nullptr; }
    // Команда вида ? и =0..most одного числа.
    void option(Ask ask, uint32_t most, uint32_t& v);

    void reset();
    bool any_open() const;
    bool link_arg(uint32_t& at, uint32_t& link) const; // номер соединения при CIPMUX=1
    void drop(uint32_t link, bool tell);
    void link_line(uint32_t link, const char* what);
    void flush_send();
    void through_send();
    void ipd();
    void connected_lines() { say("WIFI CONNECTED\r\nWIFI GOT IP\r\n"); }
    void state_line(uint32_t link, const char* name);

    void do_gmr(Ask), do_rst(Ask), do_uart(Ask), do_sysstore(Ask), do_plain(Ask);
    void do_cwmode(Ask), do_cwjap(Ask), do_cwlap(Ask), do_cwqap(Ask), do_cwautoconn(Ask), do_cipsta(Ask), do_cifsr(Ask);
    void do_cwlapopt(Ask), do_cwstate(Ask), do_mac(Ask), do_cipdns(Ask);
    void do_cipmux(Ask), do_cipstart(Ask), do_cipsend(Ask), do_cipsendex(Ask), do_cipclose(Ask), do_cipstatus(Ask), do_cipstate(Ask);
    void do_cipmode(Ask), do_cipdinfo(Ask), do_cipserver(Ask), do_cipservermaxconn(Ask), do_cipsto(Ask), do_ciprecvmode(Ask), do_ciprecvdata(Ask),
        do_ciprecvlen(Ask);
    void do_cipdomain(Ask), do_ping(Ask), do_sntpcfg(Ask), do_sntptime(Ask), do_timestamp(Ask);

    AtNet* net_         = nullptr;
    const char* name_   = ""; // команда с хвостом _CUR или _DEF
    const char* answer_ = nullptr;
    Mode mode_          = Mode::Line;
    Wait wait_          = Wait::None;
    bool echo_ = true, online_ = false, overlong_ = false, ex_ = false;
    bool left_    = false; // программа вышла из сети сама
    uint32_t now_ = 0, since_ = 0, asked_at_ = 0;
    uint32_t cwmode_ = 1, autoconn_ = 1, mux_ = 0, through_ = 0, dinfo_ = 0, passive_ = 0, timeout_ = 180, store_ = 1;
    uint32_t uart_[5]  = {115200, 8, 1, 0, 0};
    uint32_t lap_mask_ = kLapAll;
    uint32_t sntp_     = 0;
    int32_t zone_      = 0; // минут к UTC
    char zone_text_[8] = "0", time_server_[64] = "pool.ntp.org";
    uint32_t link_   = 0; // соединение отправки или открытия
    uint32_t server_ = 0, server_most_ = kLinks;
    uint32_t turn_     = 0;
    uint32_t ipd_left_ = 0, ipd_link_ = 0;
    uint32_t head_n_ = 0, head_at_ = 0;       // заголовок +IPD, ещё не отданный
    uint32_t want_ = 0, have_ = 0, gone_ = 0; // отправка: длина, набрано, ушло
    uint32_t burst_  = 0;                     // байт прозрачного режима с последней паузы
    uint32_t line_n_ = 0;
    uint32_t say_in_ = 0, say_out_ = 0;
    char head_[64];
    Link links_[kLinks];
    Arg args_[kArgs];
    char line_[kLine];
    uint8_t data_[kSendMost];
    char say_[kSay];
};

} // namespace esp32bridge
