// SPDX-License-Identifier: MIT
// Виртуальный ESP8266 моста (esp32bridge/at): команды, отправка, приём,
// остановка по квитированию.
#include <cstdint>
#include <cstring>
#include <string>

#include "at/at_modem.h"

#include "testing.h"

namespace {

using namespace esp32bridge;
using std::string;

struct FakeNet : AtNet {
    struct Link {
        bool open = false;
        string in, sent;
    };
    Link links[AtModem::kLinks];
    bool up           = true;
    uint32_t tx_room  = 100000;
    uint32_t tx_piece = 100000;
    uint16_t port     = 0;
    string asked;
    uint32_t clock = 0;

    bool online() override { return up; }
    Station station() override {
        Station s;
        std::strcpy(s.ssid, "home");
        std::strcpy(s.ip, "192.168.1.7");
        std::strcpy(s.gate, "192.168.1.1");
        std::strcpy(s.mask, "255.255.255.0");
        std::strcpy(s.mac, "5c:cf:7f:01:02:03");
        s.channel = 6;
        s.rssi    = -50;
        return s;
    }
    void scan(const char* ssid) override { asked = ssid != nullptr ? ssid : "*"; }
    void open(uint32_t link, LinkKind kind, const char* host, uint16_t p, uint16_t local, uint32_t follow) override {
        links[link] = Link();
        asked = std::to_string(link) + "|" + std::to_string(static_cast<int>(kind)) + "|" + host + "|" + std::to_string(p) + "|" + std::to_string(local) + "|" +
                std::to_string(follow);
    }
    void aim(uint32_t link, const char* host, uint16_t p) override { asked = std::to_string(link) + "|" + host + "|" + std::to_string(p); }
    void close(uint32_t link) override { links[link].open = false; }
    uint32_t write(uint32_t link, const uint8_t* p, uint32_t n) override {
        if (n > tx_piece) n = tx_piece;
        if (n > tx_room) n = tx_room;
        tx_room -= n;
        links[link].sent.append(reinterpret_cast<const char*>(p), n);
        return n;
    }
    uint32_t waiting(uint32_t link) override { return static_cast<uint32_t>(links[link].in.size()); }
    uint32_t read(uint32_t link, uint8_t* out, uint32_t cap) override {
        string& in       = links[link].in;
        const uint32_t n = cap < in.size() ? cap : static_cast<uint32_t>(in.size());
        std::memcpy(out, in.data(), n);
        in.erase(0, n);
        return n;
    }
    void remote(uint32_t, char (&ip)[16], uint16_t& p, uint16_t& local) override {
        std::strcpy(ip, "10.0.0.9");
        p     = 80;
        local = 50000;
    }
    void listen(uint16_t p) override { port = p; }
    void resolve(const char* host) override { asked = host; }
    void ping(const char* host) override { asked = host; }
    void sync_time(const char* server) override { asked = server; }
    uint32_t time() override { return clock; }
};

Heard heard(const char* ssid) {
    Heard h;
    h.ssid    = ssid;
    h.mac     = "00:11:22:33:44:55";
    h.ecn     = 3;
    h.channel = 11;
    h.rssi    = -61;
    h.bgn     = 7;
    return h;
}

struct Bench {
    FakeNet net;
    AtModem at;

    Bench() {
        at.start(net);
        CHECK(out() == "\r\nready\r\n");
        CHECK(ask("ATE0") == "ATE0\r\r\n\r\nOK\r\n");
    }
    void put(const string& s) { CHECK_EQ(at.receive(reinterpret_cast<const uint8_t*>(s.data()), static_cast<uint32_t>(s.size())), s.size()); }
    string out(uint32_t piece = 64) {
        string s;
        uint8_t b[2048];
        for (uint32_t n = 0; (n = at.pull(b, piece)) != 0;) {
            s.append(reinterpret_cast<const char*>(b), n);
        }
        return s;
    }
    string ask(const string& line) {
        put(line + "\r\n");
        return out();
    }
    void connect(uint32_t link = 0) {
        const string id = std::to_string(link);
        ask(link != 0 ? "AT+CIPSTART=" + id + ",\"TCP\",\"h\",80" : "AT+CIPSTART=\"TCP\",\"h\",80");
        at.opened(link, true);
        out();
    }
};

const char kOk[]    = "\r\nOK\r\n";
const char kError[] = "\r\nERROR\r\n";

void test_simple() {
    Bench b;
    CHECK(b.ask("AT") == kOk);
    CHECK(b.ask("") == "");
    CHECK(b.ask("AT+NOSUCH") == kError);
    CHECK(b.ask("AT+CIPMUXX?") == kError);
    CHECK(b.ask("hello") == kError);
    CHECK(b.ask("AT+CWMODE?") == "+CWMODE:1\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CWMODE_DEF?") == "+CWMODE_DEF:1\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CWMODE=4") == kError);
    CHECK(b.ask("AT+CWMODE=?") == kOk);
    CHECK(b.ask("AT+UART_CUR=9600,8,1,0,2") == kOk);
    CHECK(b.ask("AT+UART_CUR?") == "+UART_CUR:9600,8,1,0,2\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+UART_CUR=9600,8,1") == kError);
    CHECK(b.ask("AT" + string(600, 'x')) == kError);
    CHECK(b.ask("AT") == kOk);
    CHECK(b.ask("AT+GMR").find("AT version:") == 0);
    CHECK(b.ask("AT+CIFSR") == "+CIFSR:STAIP,\"192.168.1.7\"\r\n+CIFSR:STAMAC,\"5c:cf:7f:01:02:03\"\r\n\r\nOK\r\n");
}

void test_wifi() {
    Bench b;
    CHECK(b.ask("AT+CWJAP?").find("+CWJAP:\"home\",\"") == 0);
    // Программа общую сеть не меняет: любое имя - та же сеть, соединения рвутся.
    const string joined = "WIFI CONNECTED\r\nWIFI GOT IP\r\n";
    b.connect();
    CHECK(b.ask("AT+CWJAP=\"a\\,\\\"b\",\"p\\\\w\"") == "CLOSED\r\nWIFI DISCONNECT\r\n" + joined + kOk);
    CHECK(b.ask("AT+CWJAP?").find("+CWJAP:\"home\",\"") == 0);
    CHECK(b.ask("AT+CWJAP=1") == kError);
    // Сети нет: ждать её, а не вечно.
    b.net.up = false;
    b.at.lost();
    CHECK(b.out() == "WIFI DISCONNECT\r\n");
    CHECK(b.ask("AT+CWJAP?") == "No AP\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPSTART=\"TCP\",\"h\",80") == "no ip\r\n\r\nERROR\r\n");
    CHECK(b.ask("AT+CWJAP_CUR=\"n\",\"p\"") == "");
    CHECK(b.ask("AT") == "\r\nbusy p...\r\n");
    b.at.joined();
    CHECK(b.out() == joined + kOk);
    b.at.lost();
    b.out();
    b.ask("AT+CWJAP=\"n\",\"p\"");
    b.at.tick(15000);
    CHECK(b.out() == "+CWJAP:1\r\n\r\nERROR\r\n");
    // Вышла сама - возвращение сети её не касается.
    b.net.up = true;
    b.at.joined();
    CHECK(b.out() == joined);
    CHECK(b.ask("AT+CWQAP") == "\r\nOK\r\nWIFI DISCONNECT\r\n");
    b.at.joined();
    CHECK(b.out() == "");
    CHECK(b.ask("AT+CWSTATE?") == "+CWSTATE:4,\"\"\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CWJAP=\"n\",\"p\"") == joined + kOk);
    b.ask("AT+CWLAP");
    CHECK(b.net.asked == "*");
    b.at.scanned(heard("net"));
    CHECK(b.at.scan_room());
    b.at.scan_done(true);
    CHECK(b.out() == "+CWLAP:(3,\"net\",-61,\"00:11:22:33:44:55\",11,-1,-1,0,0,7,0)\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CWLAPOPT=1,23") == kOk);
    b.ask("AT+CWLAP"); // эфир занят
    b.at.scan_done(false);
    CHECK(b.out() == kError);
    // Сетей больше, чем входит в буфер: сеть подаётся, когда есть место.
    b.ask("AT+CWLAP");
    string list;
    for (int i = 0; i < 100; ++i) {
        while (!b.at.scan_room()) {
            list += b.out();
        }
        b.at.scanned(heard("net"));
    }
    b.at.scan_done(true);
    list += b.out();
    CHECK_EQ(list.size(), 100 * std::strlen("+CWLAP:(3,\"net\",-61,11)\r\n") + std::strlen("\r\nOK\r\n"));
    b.connect();
    b.at.lost();
    CHECK(b.out() == "CLOSED\r\nWIFI DISCONNECT\r\n");
    CHECK(b.ask("AT+CIPSTATUS") == "STATUS:5\r\n\r\nOK\r\n");
    b.at.joined();
    CHECK(b.out() == joined);
    b.ask("AT+PING=\"ya.ru\"");
    b.at.pinged(12);
    CHECK(b.out() == "+PING:12\r\n\r\nOK\r\n");
    b.ask("AT+PING=\"ya.ru\"");
    b.at.pinged(-1);
    CHECK(b.out() == "+PING:TIMEOUT\r\n\r\nERROR\r\n");
    b.ask("AT+CIPDOMAIN=\"ya.ru\"");
    b.at.resolved("5.255.255.70");
    CHECK(b.out() == "+CIPDOMAIN:5.255.255.70\r\n\r\nOK\r\n");
}

void test_send() {
    Bench b;
    CHECK(b.ask("AT+CIPSEND=5") == "link is not valid\r\n\r\nERROR\r\n");
    b.ask("AT+CIPSTART=\"TCP\",\"example.com\",8080");
    CHECK(b.net.asked == "0|0|example.com|8080|0|0");
    b.at.opened(0, false);
    CHECK(b.out() == "CLOSED\r\n\r\nERROR\r\n");
    b.ask("AT+CIPSTART=\"UDP\",\"h\",53,1234");
    CHECK(b.net.asked == "0|1|h|53|1234|0");
    b.at.opened(0, true);
    CHECK(b.out() == "CONNECT\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPSTART=\"TCP\",\"h\",80") == "ALREADY CONNECTED\r\n\r\nERROR\r\n");
    CHECK(b.ask("AT+CIPSTATUS") == "STATUS:3\r\n+CIPSTATUS:0,\"UDP\",\"10.0.0.9\",80,50000,0\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPSEND=2049") == kError);

    // Буфер отправки сети полон: SEND OK - когда ушло всё.
    b.net.tx_room = 3;
    CHECK(b.ask("AT+CIPSEND=00005") == "\r\nOK\r\n\r\n>");
    b.put("AT\r\nx");
    CHECK(b.out() == "\r\nRecv 5 bytes\r\n");
    CHECK(b.ask("AT") == "\r\nbusy p...\r\n");
    b.net.tx_room = 100;
    b.at.tick(1);
    CHECK(b.out() == "\r\nSEND OK\r\n");
    CHECK(b.net.links[0].sent == "AT\r\nx");

    b.net.links[0].sent.clear();
    b.ask("AT+CIPSENDEX=50");
    b.put("abc\\0");
    CHECK(b.out() == "\r\nRecv 3 bytes\r\n\r\nSEND OK\r\n");
    CHECK(b.net.links[0].sent == "abc");

    CHECK(b.ask("AT+CIPCLOSE") == "CLOSED\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPCLOSE") == kError);
}

void test_receive() {
    Bench b;
    b.connect();
    b.net.links[0].in = "hello";
    CHECK(b.out() == "\r\n+IPD,5:hello");
    b.ask("AT+CIPDINFO=1");
    b.net.links[0].in = "x";
    CHECK(b.out() == "\r\n+IPD,1,\"10.0.0.9\",80:x");
    b.ask("AT+CIPDINFO=0");

    // Ответ на команду не попадает внутрь куска.
    b.net.links[0].in = "0123456789";
    uint8_t p[16];
    CHECK_EQ(b.at.pull(p, 14), 14); // заголовок 10 байт и 4 данных
    CHECK(b.ask("AT") == "456789\r\nOK\r\n");

    // Программа не читает: сеть остаётся нетронутой, ничего не теряется.
    string all;
    for (uint32_t i = 0; i < 5000; ++i) {
        all += static_cast<char>(i * 7u + i / 256u);
    }
    b.net.links[0].in = all;
    CHECK_EQ(b.at.pull(p, 16), 16);
    for (uint32_t t = 0; t < 1000; ++t) {
        b.at.tick(t);
    }
    CHECK_EQ(b.net.links[0].in.size(), 5000u - 4u); // "\r\n+IPD,1460:" - 12 байт
    b.at.closed(0);                                 // сервер закрыл: сначала дочитать
    const string s = string(reinterpret_cast<char*>(p), 16) + b.out(7);
    string got;
    size_t at = 0;
    while (s.compare(at, 7, "\r\n+IPD,") == 0) {
        const size_t colon  = s.find(':', at);
        const size_t n      = std::stoul(s.substr(at + 7));
        got                += s.substr(colon + 1, n);
        at                  = colon + 1 + n;
    }
    CHECK(got == all);
    CHECK(s.substr(at) == "CLOSED\r\n");

    // Закрытие посреди куска: длина сдержана.
    b.connect();
    b.net.links[0].in = "0123456789";
    CHECK_EQ(b.at.pull(p, 14), 14);
    CHECK(b.ask("AT+CIPCLOSE") == string(6, '\0') + "CLOSED\r\n\r\nOK\r\n");
}

void test_mux() {
    Bench b;
    CHECK(b.ask("AT+CIPSERVER=1,80") == kError);
    CHECK(b.ask("AT+CIPMUX=1") == kOk);
    CHECK(b.ask("AT+CIPMODE=1") == "CIPMUX must be 0\r\n\r\nERROR\r\n");
    CHECK(b.ask("AT+CIPMODE=0") == kOk);
    b.ask("AT+CIPSTART=4,\"SSL\",\"h\",443");
    b.at.opened(4, true);
    CHECK(b.out() == "4,CONNECT\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPSTART=5,\"TCP\",\"h\",80") == kError);
    CHECK(b.ask("AT+CIPMUX=0") == "link is builded\r\n\r\nERROR\r\n");
    CHECK(b.ask("AT+CIPSERVER=1,80") == kOk);
    CHECK_EQ(b.net.port, 80);
    CHECK_EQ(b.at.accepted(), 0);
    CHECK(b.out() == "0,CONNECT\r\n");
    b.net.links[0].in = "ab";
    b.net.links[4].in = "cde";
    const string s    = b.out();
    CHECK(s == "\r\n+IPD,0,2:ab\r\n+IPD,4,3:cde" || s == "\r\n+IPD,4,3:cde\r\n+IPD,0,2:ab");
    b.ask("AT+CIPSEND=4,2");
    b.put("hi");
    CHECK(b.net.links[4].sent == "hi");
    b.out();
    CHECK(b.ask("AT+CIPCLOSE=5") == "0,CLOSED\r\n4,CLOSED\r\n\r\nOK\r\n");
}

void test_through() {
    Bench b;
    b.connect();
    CHECK(b.ask("AT+CIPSEND") == kError);
    CHECK(b.ask("AT+CIPMODE=1") == kOk);
    b.at.tick(100);
    CHECK(b.ask("AT+CIPSEND") == "\r\nOK\r\n\r\n>");
    b.put("AT\r\n");
    b.net.links[0].in = "raw";
    CHECK(b.out() == "raw");
    b.at.tick(110);
    CHECK(b.net.links[0].sent == "");
    b.at.tick(120);
    CHECK(b.net.links[0].sent == "AT\r\n");
    b.put("a+++");
    b.at.tick(150);
    CHECK(b.net.links[0].sent == "AT\r\na+++");

    // Сеть не берёт: приём встаёт, лишнего не принято.
    b.net.tx_room = 0;
    const string big(3000, 'z');
    const uint32_t took = b.at.receive(reinterpret_cast<const uint8_t*>(big.data()), 3000);
    CHECK_EQ(took, 1460);
    // Сервер закрыл соединение: модуль говорит об этом и ждёт команд; +++
    // программы, не заметившей обрыва, следующую команду не портит.
    b.at.closed(0);
    CHECK(b.out() == "\r\nCLOSED\r\n");
    b.put("+++");
    b.at.tick(230);
    CHECK(b.ask("AT") == kOk);

    b.connect();
    b.ask("AT+CIPSEND");
    b.at.lost();
    CHECK(b.out() == "\r\nCLOSED\r\nWIFI DISCONNECT\r\n");
    CHECK(b.ask("AT") == kOk);
}

void test_passive() {
    Bench b;
    b.connect();
    CHECK(b.ask("AT+CIPRECVMODE=1") == kOk);
    CHECK(b.ask("AT+CIPRECVDATA=10") == kError);
    b.net.links[0].in = string(2000, 'q');
    CHECK(b.out() == "\r\n+IPD,2000\r\n");
    CHECK(b.out() == "");
    CHECK(b.ask("AT+CIPRECVLEN?") == "+CIPRECVLEN:2000,0,0,0,0\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPRECVDATA=1990") == "+CIPRECVDATA:1460," + string(1460, 'q') + "\r\nOK\r\n\r\n+IPD,540\r\n");
    CHECK(b.ask("AT+CIPRECVDATA=5") == "+CIPRECVDATA:5,qqqqq\r\nOK\r\n\r\n+IPD,535\r\n");
}

void test_restart_and_stall() {
    Bench b;
    b.connect();
    b.put("AT+RST\r\n");
    CHECK(!b.net.links[0].open);
    CHECK(b.out() == kOk);
    b.put("AT\r\n"); // пока перезапускается - теряется
    b.at.tick(299);
    CHECK(b.out() == "");
    b.at.tick(300);
    CHECK(b.out() == "\r\nready\r\nWIFI CONNECTED\r\nWIFI GOT IP\r\n");
    CHECK(b.ask("AT") == "AT\r\r\n\r\nOK\r\n"); // эхо снова есть

    // Ответы не забирают: модуль перестаёт брать команды и ничего не роняет.
    string lines;
    for (uint32_t i = 0; i < 1000; ++i) {
        lines += "AT\r\n";
    }
    uint32_t at = 0, answers = 0;
    string s;
    while (at < lines.size()) {
        const uint32_t n = b.at.receive(reinterpret_cast<const uint8_t*>(lines.data()) + at, static_cast<uint32_t>(lines.size()) - at);
        CHECK(n != 0 && (at != 0 || n < lines.size()));
        if (n == 0) break;
        at += n;
        s  += b.out();
    }
    for (size_t p = 0; (p = s.find("OK\r\n", p)) != string::npos; ++p) {
        ++answers;
    }
    CHECK_EQ(answers, 1000);
}

void test_udp_and_time() {
    Bench b;
    b.ask("AT+CIPSTART=\"UDP\",\"0.0.0.0\",0,1069,2");
    CHECK(b.net.asked == "0|1|0.0.0.0|0|1069|2");
    b.at.opened(0, true);
    b.out();
    b.ask("AT+CIPSEND=2,\"pool.ntp.org\",123");
    CHECK(b.net.asked == "0|pool.ntp.org|123");
    b.put("hi");
    CHECK(b.out() == "\r\nRecv 2 bytes\r\n\r\nSEND OK\r\n");
    CHECK(b.ask("AT+CIPSEND=2,\"h\"") == kError);
    CHECK(b.ask("AT+CIPSTATE?") == "+CIPSTATE:0,\"UDP\",\"10.0.0.9\",80,50000,0\r\n\r\nOK\r\n");

    CHECK(b.ask("AT+CIPSNTPTIME?") == "+CIPSNTPTIME:Thu Jan 01 00:00:00 1970\r\n\r\nOK\r\n");
    b.net.clock = 1798372805; // 2026-12-27 12:00:05
    CHECK(b.ask("AT+CIPSNTPCFG=1,3,\"ntp.org\",\"time.google.com\"") == kOk);
    CHECK(b.net.asked == "ntp.org");
    CHECK(b.ask("AT+CIPSNTPTIME?") == "+CIPSNTPTIME:Sun Dec 27 15:00:05 2026\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPSNTPCFG=1,-0330") == kOk);
    CHECK(b.ask("AT+CIPSNTPTIME?") == "+CIPSNTPTIME:Sun Dec 27 08:30:05 2026\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPSNTPCFG?") == "+CIPSNTPCFG:1,-0330,\"ntp.org\"\r\n\r\nOK\r\n");
    CHECK(b.ask("AT+CIPSNTPCFG=1,x") == kError);

    Bench s;
    s.ask("AT+CIPMUX=1");
    CHECK(s.ask("AT+CIPSERVERMAXCONN=1") == kOk);
    s.ask("AT+CIPSERVER=1,23");
    CHECK_EQ(s.at.accepted(), 0);
    CHECK_EQ(s.at.accepted(), -1);
}

// Программы Спектрума: их разбор ответов, байт за байтом. Соединение
// открывается сразу, сервер отвечает заранее данным и закрывает.
struct Program {
    Bench b;
    string in, reply;

    void send(const string& s) {
        b.put(s);
        if (s.find("CIPSTART") != string::npos) {
            b.at.opened(0, true);
        } else if (b.net.links[0].sent.size() != 0 && !reply.empty()) {
            b.net.links[0].in = reply;
            reply.clear();
            b.at.closed(0);
        }
        in += b.out();
    }
    int get() { // -1 - на плате программа здесь повисла бы
        if (in.empty()) return -1;
        const int c = static_cast<uint8_t>(in[0]);
        in.erase(0, 1);
        return c;
    }
    void wait(char stop) {
        int c = 0;
        while (c != stop && c != -1) {
            c = get();
        }
        CHECK(c == stop);
    }
    // Moon Rabbit, uGoph, next-http: OK, ERROR и FAIL в любом месте потока.
    bool ok_or_error() {
        const char* const words[] = {"OK\r", "ERROR\r", "FAIL\r"};
        string seen;
        for (int c = get(); c != -1; c = get()) {
            seen += static_cast<char>(c);
            for (int i = 0; i < 3; ++i) {
                const string w = words[i];
                if (seen.size() < w.size() || seen.compare(seen.size() - w.size(), w.size(), w) != 0) continue;
                wait('\n');
                return i == 0;
            }
        }
        CHECK(false);
        return false;
    }
    // NedoOS: ответ - одна непустая строка.
    string answer() {
        int c = get();
        while (c == '\r' || c == '\n') {
            c = get();
        }
        string s;
        for (; c != '\r' && c != -1; c = get()) {
            s += static_cast<char>(c);
        }
        CHECK(get() == '\n');
        return s;
    }
    // Все куски +IPD до слова CLOSED.
    string page() {
        string got;
        for (;;) {
            const int c = get();
            if (c == 'O') {
                in.erase(0, 4);
                return got;
            }
            if (c == -1) break;
            if (c != '+') continue;
            in.erase(0, 4); // IPD,
            const size_t n = std::stoul(in);
            wait(':');
            got += in.substr(0, n);
            in.erase(0, n);
        }
        CHECK(false);
        return got;
    }
};

void test_programs() {
    string page = "HTTP/1.1 200 OK\r\n\r\n";
    for (uint32_t i = 0; i < 9000; ++i) {
        page += static_cast<char>(i * 11u + i / 256u);
    }
    { // Moon Rabbit на порту Evo
        Program p;
        for (const char* s : {"ATE0", "AT+CWJAP=\"a\",\"b\"", "AT+CIPSERVER=0"}) {
            p.send(string(s) + "\r\n");
            CHECK(p.ok_or_error());
        }
        p.send("AT+CIPCLOSE\r\n");
        CHECK(!p.ok_or_error());
        for (const char* s : {"AT+CIPMUX=0", "AT+CIPDINFO=0", "AT+CIPSTART=\"TCP\",\"gopher.org\",70", "AT+CIPSEND=00007"}) {
            p.send(string(s) + "\r\n");
            CHECK(p.ok_or_error());
        }
        p.wait('>');
        p.reply = page;
        p.send("/file\r\n");
        CHECK(p.ok_or_error()); // SEND OK
        CHECK(p.page() == page);
    }
    { // NedoOS: gopher, zxdb, getpic, updater, time2
        Program p;
        p.b.net.clock = 1798372805;
        p.send("AT+RST\r\n");
        p.b.at.tick(300);
        p.in            += p.b.out();
        const size_t at  = p.in.find("WIFI GOT IP");
        CHECK(at != string::npos);
        p.in.erase(0, at + 11);
        p.send("ATE0\r\n");
        p.wait('K');
        CHECK(p.get() == '\r' && p.get() == '\n');
        const char* const asks[][2] = {{"AT+CIPCLOSE", "ERROR"},
                                       {"AT+CIPDINFO=0", "OK"},
                                       {"AT+CIPMUX=0", "OK"},
                                       {"AT+CIPSERVER=0", "no change"},
                                       {"AT+CIPRECVMODE=0", "OK"},
                                       {"AT+CIPSNTPCFG=1,3,\"pool.ntp.org\",\"time.google.com\"", "OK"},
                                       {"AT+CIPSNTPTIME?", "+CIPSNTPTIME:Sun Dec 27 15:00:05 2026"}};
        for (const auto& a : asks) {
            p.in.clear(); // uartFlush
            p.send(string(a[0]) + "\r\n");
            CHECK(p.answer() == a[1]);
        }
        p.in.clear();
        p.send("AT+CIPSTART=\"TCP\",\"zxart.ee\",80\r\n");
        CHECK(p.answer() == "CONNECT");
        CHECK(p.answer() == "OK");
        p.send("AT+CIPSEND=18\r\n");
        p.wait('>');
        p.reply = page;
        p.send("GET / HTTP/1.1\r\n\r\n");
        p.wait('K'); // SEND OK
        CHECK(p.page() == page);
    }
    { // Sprinter: NETUP и TELNET
        Program p;
        for (const char* s : {"ATE0", "AT+SYSSTORE?", "AT+SYSSTORE=0", "AT+SYSLOG=1", "AT+CWMODE=1,0", "AT+SLEEP=0", "AT+UART_CUR=115200,8,1,0,3",
                              "AT+UART_CUR?", "AT+CWDHCP=1,1", "AT+CWJAP=\"a\",\"b\"", "AT+CIPDNS=1,\"8.8.8.8\"", "AT+CWLAPOPT=1,23",
                              "AT+CIPTCPOPT=5,-1,0,4000", "AT+CIPMUX=0", "AT+CIPSTART=\"TCP\",\"bbs\",23", "AT+CIPMODE=1", "AT+CIPSEND"}) {
            p.send(string(s) + "\r\n");
            CHECK(p.ok_or_error());
        }
        p.wait('>');
        p.send("login\r\n");
        p.b.at.tick(1000);
        p.b.net.links[0].in = "bye";
        p.b.at.closed(0);
        CHECK(p.b.out() == "bye\r\nCLOSED\r\n");
        p.send("AT+CIPMODE=0\r\n");
        CHECK(p.ok_or_error());
    }
}

} // namespace

void run_at_modem_tests() {
    test_simple();
    test_wifi();
    test_send();
    test_receive();
    test_mux();
    test_through();
    test_passive();
    test_restart_and_stall();
    test_udp_and_time();
    test_programs();
}
