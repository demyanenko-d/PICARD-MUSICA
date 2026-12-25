/*
 * m3u.c - плейлист m3u в формате NEZplug каталогом.
 *
 * Строка плейлиста: "файл::KSS,$9D,название,30,,3" - номер песни ($ -
 * шестнадцатеричный), название, длина и затухание (секунды или м:с),
 * запятая внутри поля - "\,". Строки ложатся в таблицу каталога, как файлы
 * образа (img.s): номер и длина - в поле кластера, затухание - в поле
 * размера. Играют они все один KSS. Плейлист читается по цепочке кластеров
 * мимо открытого файла: тот занят играющим треком.
 */

#include "m3u.h"

extern u8 fat_sec_buf[];
extern char *fat_ent_end;
void fw_tab_clear(void);
u8 fw_tab_add(void);
u8 fw_next_clus(void);

u32 m3u_kss_clus, m3u_kss_size;

static u32 s_clus, s_size;      /* сам плейлист */

/* Строка плейлиста; она же - имя для поиска в таблице. В области TR-DOS
   (раскладка - crt0.s), до 0x5E05. */
#define LINE_MAX 261
#define s_line ((char *)0x5D00)
static u16 s_len;

char *m3u_ext(const char *name, const char *ext)
{
    const char *dot = 0;
    for (; *name; ++name) if (*name == '.') dot = name;
    if (!dot) return 0;
    for (name = dot + 1; *ext && ASCII_FOLD(*name) == *ext; ++name, ++ext) {}
    return *name || *ext ? 0 : (char *)dot;
}

bool_t m3u_is(const char *name)
{
    return (bool_t)(m3u_ext(name, "m3u") != 0);
}

/* Номер записи таблицы с именем s_line, регистр не важен; 0xFFFF - нет. */
static u16 tab_find(void)
{
    u16 i;
    const char *a, *b;
    for (i = 0; i < fat_dir_count; ++i) {
        if (fw_dir_get(i)) break;
        for (a = fat_ent_name, b = s_line; *a && ASCII_FOLD(*a) == ASCII_FOLD(*b); ++a, ++b) {}
        if (!*a && !*b) return i;
    }
    return 0xFFFF;
}

/* В s_line - имя fat_ent_name с расширением ext вместо своего. */
static void swap_ext(const char *ext)
{
    char *dot = m3u_ext(fat_ent_name, ext[0] == 'k' ? "m3u" : "kss");
    char *d = s_line;
    const char *s = fat_ent_name;
    while (s != dot) *d++ = *s++;
    *d++ = '.';
    while ((*d++ = *ext++) != 0) {}
}

u16 m3u_sibling(void)
{
    if (!m3u_ext(fat_ent_name, "kss")) return 0xFFFF;
    swap_ext("m3u");
    return tab_find();
}

/* KSS по имени из s_line в m3u_kss_*. 0 - нашёлся. */
static u8 take_kss(void)
{
    if (tab_find() == 0xFFFF) return 1;
    m3u_kss_clus = fat_ent_clus;
    m3u_kss_size = fat_ent_size;
    return 0;
}

u8 m3u_open(u16 idx)
{
    const char *p, *end;
    char *d;
    s_clus = fat_ent_clus;
    s_size = fat_ent_size;
    if (!fw_clus_read(0, fat_sec_buf)) {
        /* Имя файла - до "::" первой строки, что не комментарий. */
        end = (const char *)fat_sec_buf + (s_size < 512 ? (u16)s_size : 512u);
        for (p = (const char *)fat_sec_buf; p < end;) {
            if (*p == '#' || *p == '\r' || *p == '\n') {
                while (p < end && *p != '\n') ++p;
                ++p;
                continue;
            }
            d = s_line;
            while (p + 1 < end && !(p[0] == ':' && p[1] == ':') && *p != '\n' && d < s_line + LINE_MAX - 1) *d++ = *p++;
            *d = 0;
            if (p + 1 < end && p[0] == ':' && !take_kss()) return 0;
            break;
        }
    }
    if (fw_dir_get(idx)) return 1;
    swap_ext("kss");
    return take_kss();
}

/* Поле строки с p до запятой, "\," - запятая; конец поля - ноль. Указатель
   на следующее поле - в *next. */
static char *field(char *p, char **next)
{
    char *start = p, *w = p;
    while (*p && *p != ',') {
        if (*p == '\\' && p[1]) ++p;
        *w++ = *p++;
    }
    if (*p) ++p;
    *w = 0;
    *next = p;
    return start;
}

/* Число: десятичное, с $ - шестнадцатеричное; "м:с" и "ч:м:с" - секунды. */
static u16 number(const char *s)
{
    u16 v = 0, cur = 0;
    if (*s == '$') {
        for (++s; *s; ++s) cur = (u16)(cur << 4 | (*s <= '9' ? *s - '0' : (ASCII_FOLD(*s) - 'a' + 10)));
        return cur;
    }
    for (; *s; ++s) {
        if (*s == ':') {
            v = (u16)((v + cur) * 60u);
            cur = 0;
        } else if (*s >= '0' && *s <= '9') {
            cur = (u16)(cur * 10u + (u8)(*s - '0'));
        }
    }
    return (u16)(v + cur);
}

/* Строка в s_line - запись таблицы. Название - то, что в [ ], если есть
   (у наборов HCS там имя песни), иначе всё поле. Поле начинается с [ и за ]
   есть текст - в скобках игра, а название за ними ("[Vampire Killer]
   Prologue"). */
static void line_done(void)
{
    char *p, *title, *t, *open = 0, *close = 0;
    u16 song, seconds;
    bool_t dot = FALSE;
    s_line[s_len] = 0;
    s_len = 0;
    for (p = s_line; *p && !(p[0] == ':' && p[1] == ':'); ++p) {}
    if (!*p || s_line[0] == '#') return;
    p += 2;
    (void)field(p, &p);                 /* тип: KSS */
    song = number(field(p, &p));
    title = field(p, &p);
    seconds = number(field(p, &p));
    (void)field(p, &p);                 /* петля */
    fat_ent_size = number(field(p, &p));
    fat_ent_clus = song | ((u32)seconds << 16);
    fat_ent_attr = 0;
    for (t = title; *t; ++t) {
        if (*t == '[' && !open) open = t + 1;
        if (*t == ']') close = t;
    }
    if (*title == '[' && close && close[1]) {
        for (title = close + 1; *title == ' '; ++title) {}
    } else if (open && close > open) {
        while (*open == ' ') ++open;
        while (close > open && close[-1] == ' ') --close;
        *close = 0;
        title = open;
    }
    for (p = fat_ent_name, t = title; *t; ) {
        if (*t == '.') dot = TRUE;
        *p++ = *t++;
    }
    /* Список берёт за расширение хвост после последней точки: точка в
       конце оставляет колонку пустой. play_entry её снимает. */
    if (dot) *p++ = '.';
    *p = 0;
    fat_ent_end = p;
    (void)fw_tab_add();
}

void m3u_tab_start(void)
{
    fw_tab_clear();
    fat_ent_attr = FW_ATTR_DIR;
    fat_ent_clus = 0;
    fat_ent_size = 0;
    fat_ent_name[0] = '.';
    fat_ent_name[1] = '.';
    fat_ent_name[2] = 0;
    fat_ent_end = fat_ent_name + 2;
    (void)fw_tab_add();
}

u8 m3u_load(void)
{
    u32 left = s_size, clus = s_clus;
    u16 k, n;
    u8 sec;
    m3u_tab_start();
    s_len = 0;
    while (left) {
        for (sec = 0; sec < fat_spc && left; ++sec) {
            fat_ent_clus = clus;
            if (fw_clus_read(sec, fat_sec_buf)) return 1;
            n = left < 512 ? (u16)left : 512u;
            left -= n;
            for (k = 0; k < n; ++k) {
                const char c = (char)fat_sec_buf[k];
                if (c == '\n') line_done();
                else if (c != '\r' && s_len < LINE_MAX - 1) s_line[s_len++] = c;
            }
        }
        if (!left) break;
        fat_ent_clus = clus;
        if (fw_next_clus()) break;
        clus = fat_ent_clus;
    }
    if (s_len) line_done();
    return 0;
}
