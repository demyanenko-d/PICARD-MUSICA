// SPDX-License-Identifier: MIT
#pragma once

// Навигатор образов Beta Disk: тома SD, USB, WIFI (виден, но не входится) и
// RECENT; в каталоге сначала каталоги, по алфавиту без учёта регистра (CP866).
// Отмеченные файлы - набор для диска TR-DOS только для чтения, до смены списка.
// Последний каталог и образы - в PSRAM, переживают сброс платы.

#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "machine/nav/nav_page.h"
#include "machine/nav/nav_run.h"

namespace machine::nav {

inline constexpr uint8_t kVolSd   = 0;
inline constexpr uint8_t kVolUsb  = 1;
inline constexpr uint8_t kVolWifi = 2;
inline constexpr uint8_t kVolumes = 3;
inline constexpr int kRecent      = 10;
inline constexpr int kPathBytes   = 192;
inline constexpr int kNameBytes   = 96; // длинное имя носителя целиком: по обрезанному файл не открыть
inline constexpr char kUp[]       = "..";

enum class Kind : uint8_t { Volume, Recent, Dir, Image, RecentImage, File, Entry };

// Строчная CP866 - в прописную: латиница, а..п (A0..AF -> 80..8F), р..я
// (E0..EF -> 90..9F), ё (F1 -> F0).
inline uint8_t fold(uint8_t c) {
    if (c >= 'a' && c <= 'z') return static_cast<uint8_t>(c - 32);
    if (c >= 0xa0 && c <= 0xaf) return static_cast<uint8_t>(c - 0x20);
    if (c >= 0xe0 && c <= 0xef) return static_cast<uint8_t>(c - 0x50);
    if (c == 0xf1) return 0xf0;
    return c;
}

// Части подряд в dst ёмкостью cap с нулём; длинное обрезается.
inline void cut(char* dst, size_t cap, std::initializer_list<const char*> parts) {
    size_t n = 0;
    for (const char* s : parts) {
        while (*s != 0 && n + 1 < cap) {
            dst[n++] = *s++;
        }
    }
    dst[n] = 0;
}

// Последний элемент пути: "/A/B.TRD" -> "B.TRD".
inline const char* base_name(const char* path) {
    const char* s = std::strrchr(path, '/');
    return s != nullptr ? s + 1 : path;
}

struct Item {
    Kind kind;
    uint8_t vol;           // том: у Volume, RecentImage
    bool enabled;          // Volume, Recent: можно войти; Entry: программа запускается
    char name[kNameBytes]; // Entry: имя TR-DOS в 8 знаков, пробел, тип
    bool marked;           // File: отмечен в набор
    uint32_t size;         // File: длина, байт
};

// Пункт без имени и без отметки; имя заполняет вызывающий.
constexpr Item make_item(Kind kind, uint8_t vol, bool enabled, uint32_t size = 0) {
    return Item{kind, vol, enabled, {}, false, size};
}

struct Place {
    uint8_t vol;
    char path[kPathBytes]; // "/" или "/GAMES/DIZZY"; у образа - путь к файлу
};

struct Memory {
    uint32_t magic;
    Place last;
    uint8_t recent_count;
    Place recent[kRecent];
    uint32_t sum;
};

// Носитель: present - доступен; list - каталог path тома vol: каталоги и
// файлы в out (не больше cap), возврат - число или -1 при отказе.
struct Media {
    bool (*present)(uint8_t vol);
    int (*list)(uint8_t vol, const char* path, Item* out, int cap);
};

enum class Pick : uint8_t { None, Moved, Image, Program, Basic };

class Navigator;

// Действия платы по запросам страницы обмена: вставка, извлечение, имя
// образа в дисководе (пустая строка - пусто).
struct Board {
    bool (*mount)(int drive, const Place& image, bool read_only);
    bool (*eject)(int drive); // false - дисковод ещё держит прежний образ
    const char* (*drive_name)(int drive);
    // Диск из отмеченных файлов каталога nv.where() - в дисковод. Ответ -
    // page::Result; при NoFile и Fragments bad - пункт файла.
    page::Result (*mount_set)(int drive, const Navigator& nv, int& bad);
    // Байт page::kFlags.
    uint8_t (*flags)();
    // EXT BDI: включить или выключить эмулятор - page::Reset, Wait или Fail.
    page::Result (*switch_emulator)(bool on);
    // Запуск: len байт файла с at в dst. Ответ - длина файла, -1 - отказ;
    // len 0 - только длина.
    int32_t (*read)(const Place& file, uint32_t at, uint8_t* dst, uint32_t len);
    // Банк N1 окна навигатора: данные кусков Run.
    uint8_t* (*data)();
    // Образ в дисководе - для записи.
    bool (*writable)(int drive);
    // Программа запущена (последний кусок Run): звук прежней программы -
    // сбросить. nullptr - не нужно.
    void (*program_started)();
};

using ReadFn = int32_t (*)(const Place& file, uint32_t at, uint8_t* dst, uint32_t len);

// Запрос со страницы обмена, если он новый: исполнить и
// перерисовать страницу; picked - выбранный образ между Enter и Mount.
void serve(Navigator& nv, Place& picked, uint8_t* page, uint8_t port_7ffd, const Board& board);

class Navigator {
public:
    // items - место под список (PSRAM), mem - память последних (PSRAM).
    void init(Item* items, int cap, Memory* mem, const Media& media);

    // Вход по NMI: последний каталог, если он ещё открывается, иначе верхний
    // уровень (или единственный доступный пункт).
    void open();
    // Пункт i: каталог, том, RECENT - вход (Moved); образ - Image, файл,
    // который запускается, - Program, где он - в picked; программа каталога
    // образа - Basic. None - нечего делать (WIFI, отказ носителя).
    Pick enter(int i, Place& picked);
    // Назад: из корня тома - на верхний уровень, из каталога образа - к
    // образу. Курсор - на пункте, из которого вышли.
    void back();
    // Каталог образа image (TRD, SCL), запуск из него - в режиме read_only.
    // false - не прочитан, список прежний.
    bool show_files(const Place& image, bool read_only, ReadFn read);
    // Каталог образа: пункт boot или единственной программы (пункт 0 - "..",
    // программа не бывает нулевой); kAutorunSeveral - программ несколько,
    // kAutorunNone - нет ни одной.
    static constexpr int kAutorunNone    = -1;
    static constexpr int kAutorunSeveral = 0;
    int autorun() const;
    // Каталог образа: в списке остаются только программы - выбор, что
    // запустить; после запуска - список, откуда вошли.
    void keep_programs();
    bool picking() const { return picking_; }
    const Place& files_image() const { return image_; }
    bool files_read_only() const { return files_ro_; }
    // Образ вставлен: в начало последних.
    void remember(const Place& image);
    // Отметка файла i: поставить или снять. Ответ - page::Result: Ok,
    // отказ TooLong, TooMany, NoRoom; не файл - Fail.
    page::Result mark(int i);
    void unmark();
    int marked() const { return marked_; }
    // Место отмеченных на диске, секторов.
    uint32_t marked_sectors() const { return marked_secs_; }

    int count() const { return count_; }
    // Пункт под курсор после смены списка.
    int cursor() const { return cursor_; }
    void point(int i) { cursor_ = i; }
    const Item& item(int i) const { return items_[i]; }
    page::Level level() const { return level_; }
    const Place& where() const { return at_; }
    // План запуска файла picked.
    RunPlan& plan() { return plan_; }

private:
    void clear();
    void show_top();
    bool show(const Place& p);
    void up_item();
    void show_recent();
    void cursor_to(Kind kind, const char* name);
    void save();
    bool single_top(int& idx) const;
    void leave_files();

    Item* items_          = nullptr;
    int cap_              = 0;
    int count_            = 0;
    int cursor_           = 0;
    int marked_           = 0;
    uint32_t marked_secs_ = 0;
    page::Level level_    = page::Level::Top;
    Place at_{};
    Place image_{};                       // Files: образ
    page::Level from_ = page::Level::Dir; // Files: откуда вошли
    bool files_ro_    = true;
    bool picking_     = false;
    Memory* mem_      = nullptr;
    Media media_{};
    RunPlan plan_{};
};

} // namespace machine::nav
