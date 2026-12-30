/*
 * songs.c - файл с несколькими песнями (.ay, SAP, SNDH, NSF, SID) каталогом.
 *
 * Число песен - в начале файла: у .ay байт 16, у SAP строка SONGS, у SNDH
 * тег ##NN, у NSF байт 6, у NSFe байт 20 (кусок INFO), у SID байт 15.
 * Сектор читается около 9 мс, поэтому заголовок смотрят только у показанных
 * строк и у файлов очереди, итог помнят разряды атрибутов записи. У .ay
 * Dual Core (байт 9 - 16) строка на пару песен: плата играет обе разом.
 * Строки каталога песен ложатся в таблицу, как у m3u: номер песни - в поле
 * кластера, длину и затухание плата берёт из файла. Названия - только у .ay,
 * у остальных "Song N". Файл - в m3u_kss_*: его же играют строки.
 */

#include <string.h>
#include "songs.h"
#include "m3u.h"

extern u8 fat_sec_buf[];
extern char *fat_ent_end;
u8 fw_tab_add(void);
void fw_tab_or(u8 bits, u16 i);

#define KIND_AY   1
#define KIND_SAP  2
#define KIND_SNDH 3
#define KIND_NSF  4
#define KIND_NSFE 5
#define KIND_SID  6
#define HEAD_MAX  2048u /* докуда искать в заголовке SAP и SNDH */
#define TITLE_MAX 60
#define AY_SONGS  18    /* .ay: смещение таблицы песен */
#define AY_PLAYER 9
#define AY_DUAL   16

static const char *const s_ext[KIND_SID] = {"ay", "sap", "sndh", "nsf", "nsfe", "sid"};
static u16 s_end;       /* конец файла, не дальше 64 КБ */
static u8 s_kind, s_sec;

/* Файл из fat_ent_* - к чтению: вид по расширению (0 - не файл песен). */
void songs_open(void)
{
    m3u_kss_clus = fat_ent_clus;
    m3u_kss_size = fat_ent_size;
    s_end = fat_ent_size >> 16 ? 0xFFFFu : (u16)fat_ent_size;
    s_sec = 0xFF;
    for (s_kind = KIND_SID; s_kind && !m3u_ext(fat_ent_name, s_ext[s_kind - 1u]); --s_kind) {}
}

/* Байт off файла из его первого кластера; дальше и за концом файла - 0. */
static u8 at(u16 off)
{
    const u8 sec = (u8)(off >> 9);
    if (off >= s_end || sec >= fat_spc) return 0;
    if (sec != s_sec) {
        fat_ent_clus = m3u_kss_clus;
        s_sec = fw_clus_read(sec, fat_sec_buf) ? 0xFF : sec;
        if (s_sec == 0xFF) return 0;
    }
    return fat_sec_buf[off & 511u];
}

/* С off в файле - строка s. */
static bool_t is_at(u16 off, const char *s)
{
    for (; *s; ++s, ++off) if (at(off) != (u8)*s) return FALSE;
    return TRUE;
}

/* Смещение .ay со своего места (старшим вперёд, со знаком) - место в файле. */
static u16 rel(u16 off)
{
    return (u16)(off + ((u16)at(off) << 8 | at(off + 1u)));
}

/* Десятичное число с off, до не цифры. */
static u16 dec_at(u16 off)
{
    u16 v = 0;
    u8 c;
    while ((c = (u8)(at(off++) - '0')) < 10) v = (u16)(v * 10u + c);
    return v;
}

/* Песен на строку: у .ay Dual Core - пара. */
static u8 step(void)
{
    return (u8)(s_kind == KIND_AY && at(AY_PLAYER) == AY_DUAL ? 2 : 1);
}

/* Строк в открытом файле; 0 и 1 - одна. */
static u16 count(void)
{
    u16 i;
    if (s_kind == KIND_AY) return is_at(0, "ZXAYEMUL") ? (u16)(at(16) + step()) / step() : 0;
    if (s_kind == KIND_NSF) return is_at(0, "NESM") ? at(6) : 0;
    if (s_kind == KIND_NSFE) return is_at(8, "INFO") ? at(20) : 0;
    if (s_kind == KIND_SID) return is_at(1, "SID") ? at(15) : 0;
    if (s_kind == KIND_SNDH && !is_at(12, "SNDH")) return 0;
    for (i = 0; i < HEAD_MAX; ++i) {
        if (s_kind == KIND_SNDH) {
            if (is_at(i, "HDNS")) return 0;
            if (i >= 16 && is_at(i, "##")) return dec_at(i + 2u);
        } else {
            if (at(i) == 0xFF) return 0; /* конец текста заголовка */
            if (is_at(i, "SONGS ")) return dec_at(i + 6u);
        }
    }
    return 0;
}

bool_t songs_many(u16 i)
{
    const u32 clus = fat_ent_clus;
    u8 bits;
    if (!(fat_ent_attr & (FW_ATTR_DIR | SONGS_SEEN))) {
        songs_open();
        if (!s_kind) return FALSE;
        bits = count() > 1 ? SONGS_SEEN | SONGS_MANY : SONGS_SEEN;
        fat_ent_clus = clus;
        fat_ent_attr |= bits;
        fw_tab_or(bits, i);
    }
    return (bool_t)((fat_ent_attr & (FW_ATTR_DIR | SONGS_MANY)) == SONGS_MANY);
}

char *put_num(char *d, u16 n)
{
    if (n >= 100) *d++ = (char)('0' + n / 100u);
    if (n >= 10) *d++ = (char)('0' + n / 10u % 10u);
    *d++ = (char)('0' + n % 10u);
    return d;
}

u8 songs_load(void)
{
    u16 n, table, k, p;
    char *d;
    u8 c, by;
    bool_t dot;
    s_sec = 0xFF; /* в буфере сектора с открытия мог побывать чужой */
    n = count();
    by = step();
    table = rel(AY_SONGS);
    m3u_tab_start();
    for (k = 0; k < n; ++k) {
        d = fat_ent_name;
        dot = FALSE;
        fat_ent_size = 0;
        if (s_kind == KIND_AY) {
            for (p = rel(table + k * by * 4u); (c = at(p)) >= ' ' && d < fat_ent_name + TITLE_MAX; ++p) {
                if (c == '.') dot = TRUE;
                *d++ = (char)c;
            }
        }
        if (d == fat_ent_name) {
            /* "Song N", N - до 256. */
            memcpy(d, "Song ", 5);
            d = put_num(d + 5, k + 1u);
            fat_ent_size = 0x100;
        }
        /* Точка в конце - как у строк m3u: колонка расширения пустая. */
        if (dot) *d++ = '.';
        *d = 0;
        fat_ent_end = d;
        fat_ent_attr = 0;
        fat_ent_clus = k * by;
        if (fw_tab_add()) break;
    }
    return 0;
}
