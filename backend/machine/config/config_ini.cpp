// SPDX-License-Identifier: MIT
#include "machine/config/config_ini.h"

#include <cstring>

#include "machine/config/config_fields.h"

namespace machine::config {
namespace {

// Виден и не пробел.
bool visible_char(char c) {
    return static_cast<unsigned char>(c) > ' ' && static_cast<unsigned char>(c) != 0x7f;
}

char upper(char c) {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

// Выбросить пробелы и непечатное, привести к верхнему регистру. Возвращает
// длину; при нехватке места - ноль, такая строка нам заведомо не нужна.
uint32_t squeeze(const char* p, uint32_t n, char* out, uint32_t cap) {
    uint32_t len = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (!visible_char(p[i])) continue;
        if (len + 1u >= cap) return 0;
        out[len++] = upper(p[i]);
    }
    out[len] = '\0';
    return len;
}

// Запись таблицы по имени. Значение пришло без пробелов, имя сравнивается
// без них же.
const Named* named_by_name(const NameTable& t, const char* v) {
    auto same = [](const char* a, const char* name) {
        for (;; ++name) {
            if (*name == ' ') continue;
            if (*a != *name) return false;
            if (*a++ == '\0') return true;
        }
    };
    for (uint32_t i = 0; i < t.count; ++i) {
        if (same(v, t.items[i].name)) return &t.items[i];
    }
    return nullptr;
}

const Named* named_by_value(const NameTable& t, uint8_t v) {
    for (uint32_t i = 0; i < t.count; ++i) {
        if (t.items[i].value == v) return &t.items[i];
    }
    return nullptr;
}

bool parse_value(const KeyDesc& k, const char* v, uint8_t& out) {
    if (*v == '\0') return false;

    if (const NameTable t = names_of(k.kind); t.items != nullptr) {
        const Named* n = named_by_name(t, v);
        if (n == nullptr) return false;
        out = n->value;
        return true;
    }

    if (k.kind == Kind::Flag) {
        if (std::strcmp(v, "1") == 0 || std::strcmp(v, "ON") == 0 || std::strcmp(v, "YES") == 0 || std::strcmp(v, "TRUE") == 0) {
            out = 1;
            return true;
        }
        if (std::strcmp(v, "0") == 0 || std::strcmp(v, "OFF") == 0 || std::strcmp(v, "NO") == 0 || std::strcmp(v, "FALSE") == 0) {
            out = 0;
            return true;
        }
        return false;
    }

    uint32_t n = 0;
    for (const char* p = v; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') return false;
        n = n * 10u + static_cast<uint32_t>(*p - '0');
        if (n > 255u) return false;
    }
    if (n < k.min || n > k.max) return false;
    out = static_cast<uint8_t>(n);
    return true;
}

// "A" или "A,B": до kJoyKeysPerAction клавиш, недостающие гнёзда пусты.
bool parse_joy_keys(const char* v, uint8_t (&out)[kJoyKeysPerAction]) {
    const NameTable keys             = names_of(Kind::Key);
    uint8_t codes[kJoyKeysPerAction] = {};
    uint32_t n                       = 0;
    char token[16];
    while (*v != '\0') {
        uint32_t len = 0;
        while (*v != '\0' && *v != ',') {
            if (len + 1u >= sizeof(token)) return false;
            token[len++] = *v++;
        }
        token[len] = '\0';
        if (*v == ',') ++v;
        if (n == kJoyKeysPerAction) return false;
        const Named* key = named_by_name(keys, token);
        if (key == nullptr) return false;
        codes[n++] = key->value;
    }
    if (n == 0) return false;
    std::memcpy(out, codes, sizeof(codes));
    return true;
}

const TextDesc* text_key(const char* key) {
    for (const TextDesc& d : kTextKeys) {
        if (std::strcmp(key, d.name) == 0) return &d;
    }
    return nullptr;
}

const KeyDesc* key_desc(const char* key) {
    for (const KeyDesc& k : kKeys) {
        if (std::strcmp(key, k.name) == 0) return &k;
    }
    return nullptr;
}

// Строковая настройка: значение - всё после "=" без пробелов по краям,
// регистр и пробелы внутри сохраняются.
bool parse_text(const TextDesc& t, const char* v, uint32_t n, Settings& s) {
    while (n > 0u && (*v == ' ' || *v == '\t')) {
        ++v;
        --n;
    }
    while (n > 0u && (v[n - 1u] == ' ' || v[n - 1u] == '\t')) {
        --n;
    }
    if (n > t.max) return false;
    for (uint32_t i = 0; i < n; ++i) {
        if (!ascii_printable(static_cast<uint8_t>(v[i]))) return false;
    }
    char* dst = text_of(s, t);
    std::memset(dst, 0, t.max + 1u);
    std::memcpy(dst, v, n);
    return true;
}

int joy_action_of(const char* key) {
    for (uint32_t i = 0; i < kJoyActions; ++i) {
        if (std::strcmp(key, kJoyActionNames[i]) == 0) return static_cast<int>(i);
    }
    return -1;
}

void count(IniResult& res, bool ok) {
    ++(ok ? res.applied : res.bad);
}

// Строка файла настроек: комментарий и строка без "=" пропускаются.
void apply_line(const char* line, uint32_t line_len, Settings& s, IniResult& res) {
    // Комментарий узнаётся по первому печатному знаку строки.
    uint32_t first = 0;
    while (first < line_len && !visible_char(line[first])) {
        ++first;
    }
    if (first == line_len) return;
    if (line[first] == ';' || line[first] == '#') return;

    uint32_t eq = first;
    while (eq < line_len && line[eq] != '=') {
        ++eq;
    }
    if (eq == line_len) return; // строки без "=" молча пропускаем

    char key[32];
    char val[32];
    const uint32_t klen = squeeze(line + first, eq - first, key, sizeof(key));
    if (const TextDesc* t = klen != 0 ? text_key(key) : nullptr) {
        count(res, parse_text(*t, line + eq + 1u, line_len - eq - 1u, s));
        return;
    }
    const uint32_t vlen = squeeze(line + eq + 1u, line_len - eq - 1u, val, sizeof(val));
    if (klen == 0 || vlen == 0) {
        ++res.bad;
        return;
    }

    if (const int action = joy_action_of(key); action >= 0) {
        count(res, parse_joy_keys(val, s.joy_keys[action]));
        return;
    }

    const KeyDesc* k = key_desc(key);
    if (k == nullptr) {
        ++res.unknown;
        return;
    }
    uint8_t parsed  = 0;
    const bool good = parse_value(*k, val, parsed);
    if (good) s.*(k->field) = parsed;
    count(res, good);
}

// Вывод файла. Считает нужную длину и при нехватке места только считает -
// так одни и те же строки и меряют, и пишут.
struct IniOut {
    char* out;
    uint32_t cap;
    uint32_t len = 0;

    void put(const char* s) {
        for (const char* p = s; *p != '\0'; ++p) {
            if (out != nullptr && len + 1u < cap) out[len] = *p;
            ++len;
        }
    }
    void section(const char* name) {
        put("\n\n; --- ");
        put(name);
        put(" ---\n");
    }
    void num(uint8_t v) {
        char buf[4];
        uint32_t n = 0;
        if (v == 0) {
            buf[n++] = '0';
        } else {
            char rev[4];
            uint32_t r = 0;
            for (uint8_t x = v; x != 0; x /= 10u) {
                rev[r++] = static_cast<char>('0' + x % 10u);
            }
            while (r != 0) {
                buf[n++] = rev[--r];
            }
        }
        buf[n] = '\0';
        put(buf);
    }
};

void put_texts(IniOut& o, const Settings& s) {
    for (const TextDesc& t : kTextKeys) {
        if (t.section != nullptr) o.section(t.section);
        o.put("\n; ");
        o.put(t.comment);
        o.put("\n");
        if (t.secret) {
            // Выгрузку пересылают; без строки пароль при заливке не трогается.
            o.put("; ");
            o.put(t.name);
            o.put(text_of(s, t)[0] != '\0' ? "= (set, not written)\n" : "= (empty)\n");
            continue;
        }
        // Пустая строка - комментарием: залитый обратно файл не стирает
        // заданное.
        if (text_of(s, t)[0] == '\0') o.put("; ");
        o.put(t.name);
        o.put("=");
        o.put(text_of(s, t));
        o.put("\n");
    }
}

void put_value(IniOut& o, const KeyDesc& k, uint8_t v) {
    const Named* n = named_by_value(names_of(k.kind), v);
    if (n != nullptr) {
        o.put(n->name);
    } else {
        o.num(v); // числом и значение вне таблицы: не потерять
    }
}

void put_joy_value(IniOut& o, const uint8_t (&codes)[kJoyKeysPerAction]) {
    const NameTable keys = names_of(Kind::Key);
    bool first           = true;
    for (const uint8_t code : codes) {
        if (code == 0) continue;
        if (!first) o.put(",");
        const Named* key = named_by_value(keys, code);
        o.put(key != nullptr ? key->name : "NONE"); // вне таблицы settings_clamp код не оставляет
        first = false;
    }
    if (first) o.put("NONE");
}

void put_joy_keys(IniOut& o, const Settings& s, const Settings& defaults) {
    o.put("\n; keys for the joystick actions in the Win+F2 mode, up to two per action separated by a comma; NONE leaves the action without keys;\n");
    o.put("; ESC and BACKSPACE cannot be bound; names: A..Z, 0..9, F1..F12, UP, DOWN, LEFT, RIGHT, ENTER, SPACE, TAB, INSERT, DELETE, HOME, END,\n");
    o.put("; PAGEUP, PAGEDOWN, KP_0..KP_9, KP_ENTER, KP_PLUS, KP_MINUS, KP_STAR, KP_SLASH, KP_DOT and the punctuation keys by name;\n");
    o.put("; FIRE2..FIRE4 reach the machine only with JOY_8BIT=1\n");
    for (uint32_t i = 0; i < kJoyActions; ++i) {
        o.put("; default ");
        put_joy_value(o, defaults.joy_keys[i]);
        o.put("\n");
        o.put(kJoyActionNames[i]);
        o.put("=");
        put_joy_value(o, s.joy_keys[i]);
        o.put("\n");
    }
}

} // namespace

IniResult ini_parse(const char* text, uint32_t len, Settings& s) {
    IniResult res;
    if (text == nullptr) return res;

    uint32_t at = 0;
    while (at < len) {
        uint32_t end = at;
        while (end < len && text[end] != '\n' && text[end] != '\r') {
            ++end;
        }
        apply_line(text + at, end - at, s, res);
        at = end + 1u;
    }
    settings_clamp(s);
    return res;
}

uint32_t ini_render(const Settings& s, char* out, uint32_t cap) {
    IniOut o{out, cap};
    o.put("; PI-CARD MUSICA board settings.\n");
    o.put(";\n");
    o.put("; Put this in the card root as set_config.txt - the board applies it\n");
    o.put("; at power-up and renames it to set_config.done.\n");
    o.put(";\n");
    o.put("; To see the current settings, put an empty get_config.txt there:\n");
    o.put("; the board writes the current settings into it and renames it to\n");
    o.put("; get_config.done.\n");

    // Распиновка - здесь, а не только в схеме: файл возвращается с платы, и
    // по нему подключают дополнительные сигналы.
    o.section("Board pins");
    o.put(";\n");
    o.put("; GPIO32  log, output, 115200 8N1        - setting LOG\n");
    o.put("; GPIO34  DOS_N, output, active low      - setting DISKSYS=TRDOS\n");
    o.put("; GPIO35  NMI, output, active low\n");
    o.put("; GPIO36  /WAIT, open drain              - setting DISKSYS=TRDOS\n");
    o.put("; GPIO37  setup / NMI button to ground\n");
    o.put("; GPIO38  Wi-Fi, transmit                - setting WIFI\n");
    o.put("; GPIO39  Wi-Fi, receive                 - setting WIFI\n");
    o.put(";\n; DOS_N and /WAIT swapped in 0.60: up to 0.50 DOS_N was on GPIO36, /WAIT on GPIO34.\n");
    o.put("; Only boards not marked PICARD MUSICA need these two wires soldered.\n");

    for (const KeyDesc& k : kKeys) {
        if (k.section != nullptr) o.section(k.section);
        o.put("\n; ");
        o.put(k.comment);
        // Умолчание берётся из самих умолчаний, разойтись с ними не может.
        o.put("; default ");
        put_value(o, k, kSettingsDefaults.*(k.field));
        o.put("\n");
        o.put(k.name);
        o.put("=");
        put_value(o, k, s.*(k.field));
        o.put("\n");
        if (k.field == kJoyKeysAfterField) put_joy_keys(o, s, kSettingsDefaults);
    }
    put_texts(o, s);

    if (out != nullptr && cap != 0) out[o.len < cap ? o.len : cap - 1u] = '\0';
    return o.len;
}

} // namespace machine::config
