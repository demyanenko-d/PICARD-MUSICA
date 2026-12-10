// SPDX-License-Identifier: MIT
#include "setup/ui/file_dialog.h"

#include <cstring>

#include "devices/storage/volumes.h"
#include "machine/nav/nav_fat.h"
#include "setup/config_ui.h"

namespace setup::ui {

namespace {

namespace nav     = machine::nav;
namespace storage = devices::storage;

const char kFootFile[] = "ENTER-OPEN  DEL-UP  ESC-CANCEL";
const char kFootSave[] = "ENTER-OPEN  N-NEW  ESC-CANCEL";
const char kFootName[] = "ENTER-SAVE DEL-ERASE ESC-BACK";

constexpr uint32_t kRowWhere = kRowList + 2u;
constexpr uint32_t kRowItems = kRowWhere + 1u;
constexpr uint32_t kItemRows = kRowSep - kRowItems;

// Открытый диалог для колбэков носителя: он один.
uint32_t s_bytes  = 0;
const char* s_ext = nullptr;
FATFS* s_fs       = nullptr;

// Имя кончается на ext, без учёта регистра.
bool has_ext(const char* name, const char* ext) {
    const size_t n = std::strlen(name), e = std::strlen(ext);
    if (n < e) return false;
    for (size_t i = 0; i < e; ++i) {
        if ((name[n - e + i] | 0x20) != (ext[i] | 0x20)) return false;
    }
    return true;
}

bool present(int vol) {
    return vol < storage::kVolumeCount && storage::volume_present(static_cast<uint8_t>(vol));
}

bool fits(const char* name, uint32_t size) {
    return size == s_bytes && (s_ext == nullptr || has_ext(name, s_ext));
}

int list(int vol, const char* path, nav::Item* out, int cap) {
    return nav::list_fat(vol, path, out, cap, s_fs[vol], &fits);
}

// Десятичное без ведущих нулей.
const char* number(uint32_t v, char* buf) {
    char tmp[12];
    uint32_t n = 0;
    do {
        tmp[n++]  = static_cast<char>('0' + v % 10u);
        v        /= 10u;
    } while (v != 0);
    for (uint32_t i = 0; i < n; ++i) {
        buf[i] = tmp[n - 1u - i];
    }
    buf[n] = 0;
    return buf;
}

} // namespace

void FileDialog::open(uint32_t bytes, TakeFn take, void* ctx, const char* ext) {
    take_ = take;
    ctx_  = ctx;
    data_ = nullptr;
    start(bytes, ext);
}

void FileDialog::open_save(const uint8_t* data, uint32_t bytes, const char* ext, const char* name) {
    take_ = nullptr;
    data_ = data;
    start(bytes, ext);
    name_from(name);
}

void FileDialog::start(uint32_t bytes, const char* ext) {
    static_assert(storage::kVolumeCount == 2, "a FATFS per volume");
    bytes_   = bytes;
    ext_     = ext;
    status_  = "";
    naming_  = false;
    replace_ = false;
    done_    = false;
    s_bytes  = bytes;
    s_ext    = ext;
    s_fs     = fs_;
    for (uint8_t v = 0; v < storage::kVolumeCount; ++v) {
        held_[v] = storage::volume_mounted(v);
    }
    nv_.init(items_, kItems, &mem_, nav::Media{&present, &list});
    nv_.open();
    top_ = 0;
}

// Тома, подключённые диалогом, снимаются: их FATFS живёт в диалоге.
void FileDialog::close() {
    for (uint8_t v = 0; v < storage::kVolumeCount; ++v) {
        if (!held_[v] && storage::volume_mounted(v)) storage::volume_detach(v);
    }
}

bool FileDialog::take(const nav::Place& at) {
    char full[3 + nav::kPathBytes];
    nav::cut(full, sizeof(full), {storage::volume_prefix(at.vol), at.path});
    if (f_open(&file_, full, FA_READ) != FR_OK) {
        status_ = "THE FILE DOES NOT OPEN";
        return false;
    }
    bool ok = f_size(&file_) == bytes_;
    if (!ok) status_ = "THE FILE SIZE IS WRONG";
    if (ok) {
        const char* why = take_(file_, chunk_, nav::base_name(at.path), ctx_);
        ok              = why == nullptr;
        if (!ok) status_ = why;
    }
    f_close(&file_);
    return ok;
}

void FileDialog::name_from(const char* s) {
    name_len_ = 0;
    while (s[name_len_] != 0 && name_len_ < kNameMax) {
        name_[name_len_] = s[name_len_];
        ++name_len_;
    }
    name_[name_len_] = 0;
}

// Имя: печатные знаки, кроме запретных у FAT.
bool FileDialog::name_key(uint8_t k) {
    status_ = "";
    if (k == KEY_ESC) {
        naming_ = false;
    } else if (k == KEY_DEL) {
        if (name_len_ != 0) name_[--name_len_] = 0;
        replace_ = false;
    } else if (k == KEY_ENTER) {
        if (name_len_ != 0 && write()) {
            done_ = true;
            close();
            return true;
        }
    } else if (k >= 0x20 && k < 0x7f && std::strchr("\\/:*?\"<>|", k) == nullptr && name_len_ < kNameMax) {
        name_[name_len_++] = static_cast<char>(k);
        name_[name_len_]   = 0;
        replace_           = false;
    }
    return false;
}

// В каталог target_: имя без расширения его получает. Есть такой файл -
// первый ENTER только спрашивает.
bool FileDialog::write() {
    char name[kNameMax + 8];
    nav::cut(name, sizeof(name), {name_, ext_ != nullptr && !has_ext(name_, ext_) ? ext_ : ""});
    char full[3 + nav::kPathBytes + sizeof(name)];
    const bool root = std::strcmp(target_.path, "/") == 0;
    nav::cut(full, sizeof(full), {storage::volume_prefix(target_.vol), target_.path, root ? "" : "/", name});
    FILINFO fi;
    if (!replace_ && f_stat(full, &fi) == FR_OK) {
        replace_ = true;
        status_  = "FILE EXISTS. ENTER: REPLACE";
        return false;
    }
    UINT put = 0;
    bool ok  = f_open(&file_, full, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK;
    if (ok) {
        ok = f_write(&file_, data_, bytes_, &put) == FR_OK && put == bytes_;
        ok = f_close(&file_) == FR_OK && ok;
    }
    if (!ok) status_ = "THE FILE IS NOT WRITTEN";
    return ok;
}

bool FileDialog::key(ConfigUi&, uint8_t k) {
    if (naming_) return name_key(k);
    const int count = nv_.count();
    int cur         = nv_.cursor();
    status_         = "";
    switch (k) {
        case KEY_UP:
            if (cur > 0) nv_.point(cur - 1);
            break;
        case KEY_DOWN:
            if (cur + 1 < count) nv_.point(cur + 1);
            break;
        case KEY_LEFT:
        case KEY_RIGHT: {
            // Страница вверх и вниз.
            const int step = static_cast<int>(kItemRows);
            cur            = k == KEY_LEFT ? cur - step : cur + step;
            nv_.point(cur < 0 ? 0 : cur >= count ? count - 1 : cur);
            break;
        }
        case KEY_ENTER:
        case KEY_SPACE: {
            if (count == 0) break;
            nav::Place picked{};
            const bool up     = std::strcmp(nv_.item(cur).name, nav::kUp) == 0;
            const nav::Pick r = nv_.enter(cur, picked);
            if (r == nav::Pick::Moved) top_ = 0;
            // Вошли в каталог - курсор на первый пункт после "..".
            if (r == nav::Pick::Moved && !up && nv_.level() == nav::page::Level::Dir && nv_.count() > 1) nv_.point(1);
            // Запись: годный файл - имя для записи поверх, в его каталог.
            if (r == nav::Pick::Image && data_ != nullptr) {
                name_from(nav::base_name(picked.path));
                target_                              = picked;
                char* const slash                    = std::strrchr(target_.path, '/');
                slash[slash == target_.path ? 1 : 0] = 0;
                naming_                              = true;
                replace_                             = false;
                break;
            }
            if (r == nav::Pick::Image && take(picked)) {
                nv_.remember(picked);
                done_ = true;
                close();
                return true;
            }
            if (r == nav::Pick::None && nv_.item(cur).kind == nav::Kind::File) status_ = "THE FILE SIZE IS WRONG";
            break;
        }
        case KEY_DEL:
            if (nv_.level() == nav::page::Level::Top) {
                close();
                return true;
            }
            nv_.back();
            top_ = 0;
            break;
        case KEY_ESC:
            close();
            return true;
        default:
            // Запись: N - новый файл в открытом каталоге.
            if (data_ != nullptr && (k | 0x20) == 'n' && nv_.level() == nav::page::Level::Dir) {
                target_  = nv_.where();
                naming_  = true;
                replace_ = false;
            }
            break;
    }
    // Курсор в окне списка.
    const int c = nv_.cursor();
    if (c < top_) top_ = static_cast<uint8_t>(c);
    if (c >= top_ + static_cast<int>(kItemRows)) top_ = static_cast<uint8_t>(c - static_cast<int>(kItemRows) + 1);
    return false;
}

const char* FileDialog::render(const ConfigUi&, Pen& p, const char*) const {
    RowBuf rb;
    char num[12];

    // Где стоим: носитель и каталог; длинный путь - хвостом.
    rb.clear();
    const nav::Place& at = nv_.where();
    if (nv_.level() == nav::page::Level::Top) {
        rb.left("SELECT A MEDIUM", 0, kInner);
    } else if (nv_.level() == nav::page::Level::Recent) {
        rb.left("RECENT", 0, kInner);
    } else {
        char where[8 + nav::kPathBytes];
        nav::cut(where, sizeof(where), {at.vol == nav::kVolSd ? "SD:" : "USB:", at.path});
        const uint32_t n = len_of(where);
        if (n <= kInner) {
            rb.left(where, 0, kInner);
        } else {
            rb.b[0] = '<';
            rb.left(where + n - (kInner - 1u), 1, kInner - 1u);
        }
    }
    rb.print(p, kRowWhere, A_HDR);

    const int count = nv_.count();
    const int cur   = nv_.cursor();
    for (uint32_t r = 0; r < kItemRows; ++r) {
        const int i = top_ + static_cast<int>(r);
        rb.clear();
        if (i >= count) {
            rb.print(p, kRowItems + r, A_N);
            continue;
        }
        const nav::Item& it = nv_.item(i);
        const bool dir      = it.kind == nav::Kind::Dir;
        const bool usable   = it.kind == nav::Kind::Image || it.kind == nav::Kind::RecentImage ||
                            ((dir || it.kind == nav::Kind::Volume || it.kind == nav::Kind::Recent) && it.enabled);
        const bool sel = i == cur;
        if (sel) {
            rb.b[0]          = static_cast<char>(CH_SEL_L);
            rb.b[kInner - 1] = static_cast<char>(CH_SEL_R);
        }
        rb.left(it.name, 1, dir || it.kind == nav::Kind::Image || it.kind == nav::Kind::File ? 20u : kInner - 2u);
        if (dir && std::strcmp(it.name, nav::kUp) != 0) {
            rb.left("<DIR>", kInner - 7u, 5);
        } else if (it.kind == nav::Kind::Image || it.kind == nav::Kind::File) {
            const char* s = number(it.size, num);
            rb.left(s, kInner - 2u - len_of(s), 8);
        }
        rb.print(p, kRowItems + r, sel ? (usable ? A_BAR : A_BAR_DIM) : (usable ? A_N : A_DIM));
    }

    // Под чертой: какой файл годится или имя записи, и что не вышло.
    p.attr = A_N;
    for (uint32_t y = kRowHelp; y < kRowHelp + kHelpRows; ++y) {
        p.at(1, y);
        p.spaces(kInner);
    }
    p.at(1, kRowHelp);
    if (naming_) {
        // Длинное имя - хвостом.
        p.puts_max("NAME: ", kInner);
        const uint32_t room = kInner - 7u;
        const char* shown   = name_len_ > room ? name_ + (name_len_ - room) : name_;
        p.puts_max(shown, room);
        p.putc('_');
    } else if (data_ != nullptr) {
        p.puts_max("N: NEW FILE IN THIS FOLDER.", kInner);
        p.at(1, kRowHelp + 1u);
        p.puts_max("ENTER ON A FILE: WRITE OVER.", kInner);
    } else {
        p.puts_max("FILE ", kInner);
        if (ext_ != nullptr) {
            p.puts_max("*", 1);
            p.puts_max(ext_, 8);
            p.puts_max(" ", 1);
        }
        p.puts_max("OF ", 3);
        p.puts_max(number(bytes_, num), 8);
        p.puts_max(" BYTES", 8);
    }
    p.at(1, kRowHelp + 2u);
    p.attr = A_CHG;
    p.puts_max(status_, kInner);
    return naming_ ? kFootName : data_ != nullptr ? kFootSave : kFootFile;
}

} // namespace setup::ui
