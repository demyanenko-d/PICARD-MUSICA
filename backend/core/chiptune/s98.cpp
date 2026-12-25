// SPDX-License-Identifier: MIT
#include "core/chiptune/s98.h"

#include <cstring>

#include "util/le_bytes.h"

#include "platform/compiler.h"
#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

using namespace detail;
using namespace vgm::fmt;
using util::le32;

namespace {

constexpr uint32_t kHeader      = 0x20;
constexpr uint32_t kDeviceBytes = 16;
constexpr uint32_t kMaxDevices  = 8;
constexpr uint32_t kOpnaClockHz = 7987200; // чип файла без таблицы устройств - PC-98
constexpr uint32_t kMaxWait     = 0xffff;
// Дополнительный заголовок VGM - сразу за основным: громкость SSG у YM2203 (6)
// и YM2608 (7), первого и второго чипа, - 0xCD/0x100 от обычной, как у libvgm
// для S98.
constexpr uint32_t kDataAt = kLogHeader + 0x20;
constexpr uint8_t kExtra[] = {12, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 4, 0x86, 0, 0xcd, 0x80, 0x86, 1, 0xcd, 0x80, 0x87, 0, 0xcd, 0x80, 0x87, 1, 0xcd, 0x80};
static_assert(kLogHeader + sizeof(kExtra) <= kDataAt, "the extra header fits before the log");
// Перевод отдаёт время обслуживанию раз в столько команд (степень двойки).
constexpr uint32_t kServiceEvery = 4096;

constexpr uint8_t kOpnaModeReg     = 0x29;
constexpr uint8_t kOpnaSixChannels = 0x80;

constexpr uint8_t kTypeYm2149 = 1;
constexpr uint8_t kTypeYm2608 = 4;
constexpr uint8_t kTypeYm2151 = 5;

// Устройство: номер типа в S98, поле частоты в заголовке VGM, команды двух
// портов у первого чипа и у второго. AY и SN76489 - в write().
struct Device {
    uint8_t type, clock_field, cmd[2][2];
};
constexpr Device kDevices[] = {
    {kTypeYm2149, kHdrAyClock, {{kCmdAy, kCmdAy}, {kCmdAy, kCmdAy}}},
    {2, kHdrOpnClock, {{kCmdOpn, kCmdOpn}, {0xa5, 0xa5}}},
    {3, 0x2c, {{kCmdOpn2, 0x53}, {0xa2, 0xa3}}},
    {kTypeYm2608, 0x48, {{0x56, 0x57}, {0xa6, 0xa7}}},
    {kTypeYm2151, 0x30, {{0x54, 0x54}, {0xa4, 0xa4}}},
    {6, kHdrOpllClock, {{kCmdOpll, kCmdOpll}, {0xa1, 0xa1}}},
    {7, 0x54, {{0x5b, 0x5b}, {0xab, 0xab}}},
    {8, 0x50, {{0x5a, 0x5a}, {0xaa, 0xaa}}},
    {9, 0x5c, {{0x5e, 0x5f}, {0xae, 0xaf}}},
    {15, kHdrAyClock, {{kCmdAy, kCmdAy}, {kCmdAy, kCmdAy}}},
    {16, kHdrSnClock, {{kCmdSn, kCmdGg}, {kCmdSn2, kCmdGg2}}},
};

// Устройство файла; dev == nullptr - плеер его не играет.
struct Slot {
    const Device* dev = nullptr;
    uint8_t second    = 0;
};

const Device* device(uint32_t type) {
    for (const Device& d : kDevices) {
        if (d.type == type) return &d;
    }
    return nullptr;
}

void write(Writer& w, const Slot& s, uint32_t port, uint8_t reg, uint8_t value) {
    const uint8_t cmd = s.dev->cmd[s.second][port];
    if (s.dev->clock_field == kHdrSnClock) { // регистр 0 - данные, 1 - стерео Game Gear
        w.put(s.dev->cmd[s.second][reg & 1u]);
        w.put(value);
        return;
    }
    // Второй AY - разряд 7 номера регистра.
    w.put3(cmd, cmd == kCmdAy ? static_cast<uint8_t>((reg & 0x7fu) | s.second << 7) : reg, value);
}

// Строка тега [p, end) в out. Не ASCII (Shift-JIS, UTF-8) - пусто: шрифта нет.
void ascii(const uint8_t* p, const uint8_t* end, char* out) {
    uint32_t n = 0;
    for (; p < end && *p >= ' ' && n + 1u < kTextBytes; ++p) {
        if (*p >= 0x7f) {
            n = 0;
            break;
        }
        out[n++] = static_cast<char>(*p);
    }
    out[n] = '\0';
}

struct Text {
    char title[kTextBytes]  = {};
    char author[kTextBytes] = {};
    char system[kTextBytes] = {};
};

// Тег: у версии 3 - "[S98]" и строки "ключ=значение", раньше - название.
void read_tag(const uint8_t* p, const uint8_t* end, Text& t) {
    if (end - p < 5 || std::memcmp(p, "[S98]", 5) != 0) {
        ascii(p, end, t.title);
        return;
    }
    char game[kTextBytes] = {};
    const struct {
        const char* key;
        char* to;
    } keys[]  = {{"title=", t.title}, {"artist=", t.author}, {"system=", t.system}, {"game=", game}};
    p        += 5;
    if (end - p >= 3 && p[0] == 0xef) p += 3; // метка UTF-8
    while (p < end && *p != 0) {
        const uint8_t* line = p;
        while (p < end && *p != 0 && *p != '\n') {
            ++p;
        }
        for (const auto& k : keys) {
            const size_t n = std::strlen(k.key);
            if (static_cast<size_t>(p - line) > n && std::memcmp(line, k.key, n) == 0) ascii(line + n, p, k.to);
        }
        if (p < end && *p == '\n') ++p;
    }
    if (t.title[0] == '\0') std::memcpy(t.title, game, sizeof(game));
}

} // namespace

SOUNDSINTH_COLD bool s98_sniff(const uint8_t* data, uint32_t size) {
    return size >= kHeader && std::memcmp(data, "S98", 3) == 0 && data[3] >= '0' && data[3] <= '3';
}

SOUNDSINTH_COLD S98Info s98_log(const uint8_t* file, uint32_t size, Writer& w, util::ServiceFn service, void* user) {
    S98Info info;
    const uint32_t mult = le32(file + 4) != 0 ? le32(file + 4) : 10u;
    const uint32_t div  = le32(file + 8) != 0 ? le32(file + 8) : 1000u;
    const uint32_t tag = le32(file + 16), data = le32(file + 20), loop = le32(file + 24);
    if (data < kHeader || data >= size) {
        info.error = "the S98 header is damaged";
        return info;
    }
    std::memset(w.out, 0, kDataAt);
    std::memcpy(w.out + kLogHeader, kExtra, sizeof(kExtra));
    w.le32(kHdrExtra, kLogHeader - kHdrExtra);
    w.at = kDataAt;

    // Таблица устройств - с версии 2: у третьей счётчик, у второй конец - тип 0.
    Slot slots[kMaxDevices];
    const uint32_t count = file[3] == '2' ? kMaxDevices : file[3] == '3' ? le32(file + 28) : 0u;
    uint32_t devices     = 0;
    for (; devices < count && devices < kMaxDevices; ++devices) {
        const uint32_t at = kHeader + devices * kDeviceBytes;
        if (at + kDeviceBytes > data) break;
        const uint32_t type = le32(file + at);
        if (type == 0 && file[3] == '2') break;
        const Device* const d = device(type);
        if (d == nullptr) continue;
        const uint32_t had = le32(w.out + d->clock_field);
        if ((had & kClockDual) != 0) continue; // третий такой же
        slots[devices] = Slot{d, static_cast<uint8_t>(had != 0 ? 1 : 0)};
        w.le32(d->clock_field, had != 0 ? had | kClockDual : le32(file + at + 4) & kClockMask);
        if (d->clock_field == kHdrAyClock) { // частота в файле - вдвое выше частоты чипа
            w.out[kHdrAyType]  = type == kTypeYm2149 ? kAyTypeYm2149 : kAyTypeAy8910;
            w.out[kHdrAyFlags] = kAyFlagPin26;
        }
        info.opm = info.opm || type == kTypeYm2151;
    }
    if (devices == 0) {
        slots[0].dev = device(kTypeYm2608);
        w.le32(slots[0].dev->clock_field, kOpnaClockHz);
    }

    // Съём начинается после инициализации драйвера: режим шести каналов
    // YM2608 в запись не попал, а каналы 4-6 играют.
    for (const Slot& s : slots) {
        if (s.dev != nullptr && s.dev->type == kTypeYm2608) write(w, s, 0, kOpnaModeReg, kOpnaSixChannels);
    }

    // Время - от начала записи, без накопления ошибки: ticks тактов, записано samples отсчётов.
    uint64_t ticks   = 0;
    uint32_t samples = 0, loop_at = 0, loop_samples = 0;
    auto sync = [&]() {
        const uint32_t now = static_cast<uint32_t>(ticks * mult * vgm::kRate / div);
        while (samples != now) {
            const uint32_t n = now - samples < kMaxWait ? now - samples : kMaxWait;
            w.wait(n);
            samples += n;
        }
    };
    const uint64_t limit = static_cast<uint64_t>(kMaxSeconds) * div / mult;
    uint32_t steps       = 0;
    for (uint32_t at = data; at < size && ticks < limit && w.at <= w.cap;) {
        if (service != nullptr && (++steps & (kServiceEvery - 1u)) == 0) service(user);
        if (at == loop) {
            sync();
            loop_at      = w.at;
            loop_samples = samples;
        }
        const uint8_t c = file[at++];
        if (c == 0xfd) break;
        if (c == 0xff) {
            ++ticks;
        } else if (c == 0xfe) { // число тактов по 7 разрядов, младшие вперёд
            uint32_t n = 0, shift = 0;
            uint8_t b = 0x80;
            for (; (b & 0x80u) != 0 && at < size; shift += 7) {
                b = file[at++];
                if (shift < 28) n |= static_cast<uint32_t>(b & 0x7fu) << shift;
            }
            ticks += n + 2u;
        } else if (at + 2 > size) {
            break;
        } else {
            const uint32_t d = c >> 1;
            if (d < kMaxDevices && slots[d].dev != nullptr) {
                sync();
                write(w, slots[d], c & 1u, file[at], file[at + 1]);
            }
            at += 2;
        }
    }
    if (ticks > limit) ticks = limit;
    sync();
    w.put(kCmdEnd);

    Text text;
    if (tag >= kHeader && tag < size) read_tag(file + tag, file + size, text);
    const uint32_t gd3_at = w.at;
    gd3(w, text.title, text.system, text.author);
    if (w.at > w.cap) return info;
    info.frames = static_cast<uint32_t>(ticks);
    info.rate   = div / mult;
    vgm_header(w, gd3_at, kDataAt, samples, info.rate, true);
    if (loop_at != 0 && samples != loop_samples) {
        w.le32(kHdrLoop, loop_at - kHdrLoop);
        w.le32(kHdrLoopSamples, samples - loop_samples);
    }
    return info;
}

} // namespace soundsinth::chiptune
