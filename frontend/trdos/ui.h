/*
 * ui.h - экран приложения.
 *
 * Сверху дека (знакоместа 0..8): статус, формат, часы, CPU и CH, VU,
 * прогресс, строка чипов, спектр, строка инфо, строка типа, кнопки. Под
 * ней нижняя панель (строки 9..22) - файловый браузер шрифтом 6x8:
 * строка 9 - путь, 10..22 - список.
 *
 * Статичная часть деки - пререндер, динамика дорисовывается
 * поверх.
 */

#ifndef UI_H
#define UI_H

#include "fw.h"

#define UI_LIST_ROWS   13
#define UI_PATH_CHARS  40   /* символов 6x8 в строке браузера */

void ui_init(void);

/** Перерисовать то, что приехало с платы; не чаще раза в кадр. */
void ui_update(void);

/** Строка с текущим каталогом, len - длина path; длинный - хвостом. */
void ui_draw_path(const char *path, u8 len);

/* Цвет строки списка, mark: биты курсора и играющего. */
#define UI_MARK_CURSOR  1
#define UI_MARK_PLAYING 2

/* is_dir у ui_draw_entry: файл, каталог (в скобках), файл-каталог (синий). */
#define UI_ENTRY_FILE 0
#define UI_ENTRY_DIR  1
#define UI_ENTRY_LIST 2
/** Одна строка списка: i - номер строки на экране, 0..UI_LIST_ROWS-1. */
void ui_draw_entry(u8 i, const char *name, u8 is_dir, u8 mark);

/** Только цвет строки i, текст не трогается. */
void ui_entry_attr(u8 i, u8 mark);

/** Сдвинуть список на строку: down - строки 1..12 на место 0..11, иначе
    0..11 на 1..12. Освободившуюся строку рисует вызывающий. */
void ui_scroll_list(bool_t down);

/** Полоса прокрутки справа от списка: окно с записи top из total (счёт от
    первой видимой записи каталога). Каталог влез в экран - полосы нет.
    Звать после каждого сдвига окна; рисует только изменившееся. */
void ui_scrollbar(u16 top, u16 total);

/** Плашка над списком шрифтом 3x5: слева каталогов и файлов (0 - не
    писать), справа место курсора pos из total (pos 0 - пусто). Рисуются
    только сменившиеся знаки. */
void ui_plate_counts(u16 dirs, u16 files);
void ui_plate_pos(u16 pos, u16 total);
/** Каталог читается: записей уже в списке - на месте номера курсора. */
void ui_plate_read(u16 count);

/** Запущен файл: формат по расширению, имя и размер - в строку инфо.
    name должен жить, пока файл играет. */
void ui_set_file(const char *name, u32 size);
/* Название вместо TITLE платы (строка плейлиста); ui_set_file сбрасывает. */
extern const char *ui_title;

/** Режим повтора 0..3: один раз, всё, один, шафл - значок на деке. */
void ui_set_repeat(u8 mode);

/** Кнопка горит 0.14 с: NEXT - >> зелёным (смена трека), FORWARD - >>
    жёлтым (F), REPEAT - режим зелёным (M). */
enum { UI_FLASH_NEXT, UI_FLASH_FORWARD, UI_FLASH_REPEAT };
void ui_flash(u8 what);

/** Сообщение об ошибке: ERROR в строке типа, текст в строке инфо; до
    следующего файла. text должен жить до тех пор. */
void ui_alarm(const char *text);
/* Идёт чтение файла: столько кадров после окна спектр рисуется через кадр
   (его кадр из прерывания отнимает время у чтения). Взводит главный цикл. */
#define UI_LOAD_FRAMES 25
extern u8 ui_load_frames;

/** H: следующая строка справки в строке инфо сразу, по кругу; после неё -
    обычный круг пунктов. */
void ui_help(void);

/** Громкость ui_vol (1..UI_VOL_MAX) и AUTO VOLUME ui_vol_auto - их меняет
    main, ui_volume рисует значок на деке; show: UI_SHOW_VOLUME или
    UI_SHOW_AUTO - этот пункт в строке инфо сразу, UI_SHOW_NONE - VOLUME с
    NOT SUPPORTED, 0 - только значок. */
#define UI_VOL_MAX     7
#define UI_SHOW_VOLUME 1
#define UI_SHOW_AUTO   2
#define UI_SHOW_NONE   3   /* пункт VOLUME: NOT SUPPORTED - плата не умеет */
extern u8 ui_vol;
extern bool_t ui_vol_auto;
void ui_volume(u8 show);

/* Сколько чипов первой модели у играющего трека, по метаданным 0x1B. */
extern u8 ui_chips;

/* Номер платы в её имени ("PI-MUSICA V0.60"): знак после V, 0 - номера
   нет. Ставит main после bus_ping. */
extern const char *board_ver;

#endif /* UI_H */
