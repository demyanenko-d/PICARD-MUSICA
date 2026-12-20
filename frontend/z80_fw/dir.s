;; dir.s - список каталога: указатели с ключом сортировки в странице
;; каталога, записи - в двух страницах данных в порядке чтения.
;;
;; Навигатору нужен готовый список: диск на каждое нажатие не перечитать,
;; а имена переменной длины без таблицы не проиндексировать. Записи и
;; указатели - в разных страницах: так в список ложится втрое больше, а
;; сортировка почти всё сравнивает внутри страницы указателей.
;;
;; Областей списка две, они растут навстречу: область 0 - от начала страниц
;; данных и от первого указателя, область 1 - от конца. Так в памяти живут
;; два каталога (у навигатора - показанный и его родитель); список, с
;; которым работают _fat_dir_load, _fat_dir_get и _fat_tab_add, - область
;; _fat_tab_dir. Её состояние держит приложение: _fat_dir_count,
;; _fat_tab_doff, _fat_tab_lim, _fat_tab_slots, отметки обхода.
;;
;; Страница указателей (_fat_page_dir, окно 0xC000..0xFFFF): указатель
;; записи i области 0 - по 0xC000 + i * 8, области 1 - по 0xFFF0 - i * 8.
;; Восемь байт:
;;   +0  место записи в страницах данных, младший байт
;;   +1  старший байт: разряды 0..5 - смещение в странице, разряд 6 - номер
;;       страницы данных (_fat_page_data + номер)
;;   +2  класс: 0 - каталог с точки, 1 - каталог, 2 - файл с точки, 3 - файл
;;   +3  ключ: 5 знаков имени, регистр приведён (fat_fold), хвост нулями.
;;       При укладке - первые 5; сортировка строит ключи заново по
;;       следующим знакам (_fat_tab_keys), после неё они - черновик
;; Указателей у двух областей вместе не больше DIR_MAX.
;;
;; Страницы данных (_fat_page_data, две) - одно пространство 0..0x8000:
;; записи подряд, область 0 вверх, область 1 вниз, в порядке чтения, в том
;; же виде, что _fat_ent_*:
;;   +0  атрибуты
;;   +1  первый кластер (4)
;;   +5  размер (4)
;;   +9  имя в CP866, ноль в конце
;; Запись не переходит границу страницы (0x4000): не влезла - за неё. Место
;; записи и есть первые два байта указателя.
;;
;; Места нет (указателей или данных) - зовётся _fat_dir_room, если там не
;; ноль: приложение отдаёт часть чужой области и возвращает A = 1 (тогда
;; запись кладётся заново) или A = 0. Места так и нет - _fat_dir_full = 1.
;;
;; Отметки обхода (_fat_cp_tab, если не ноль): перед записью номер
;; n * CP_STEP - 10 байт: место в данных (2) и место обхода (_fat_dir_tell,
;; 8). С отметки каталог дочитывается (_fat_dir_seek, _fat_dir_cont), если
;; хвост области отдали другой.
;;
;; Перед каждой записью зовётся подпрограмма из _fat_dir_hook, если там не
;; ноль (большой каталог читается секундами). Ей нельзя трогать карту;
;; окно 0xC000 - можно, запись включает свои страницы сама. Регистры она
;; портит любые, кроме IX.

        .module dir
        .globl  _fat_dir_load
        .globl  _fat_dir_cont
        .globl  _fat_dir_hook
        .globl  _fat_dir_room
        .globl  _fat_dir_get
        .globl  _fat_dir_count
        .globl  _fat_dir_full
        .globl  _fat_dir_endpos
        .globl  _fat_tab_dir
        .globl  _fat_tab_doff
        .globl  _fat_tab_lim
        .globl  _fat_tab_slots
        .globl  _fat_cp_tab
        .globl  _fat_cp_n
        .globl  _fat_tab_reset
        .globl  _fat_tab_clear
        .globl  _fat_tab_add
        .globl  _fat_tab_rec
        .globl  _fat_tab_keys
        .globl  _fat_tab_find
        .globl  _fat_key_diff
        .globl  fat_fold

        .globl  _fat_dir_next
        .globl  _fat_dir_tell
        .globl  _fat_ent_name
        .globl  _fat_ent_attr
        .globl  _fat_ent_clus
        .globl  _fat_ent_end
        .globl  _fat_page_dir
        .globl  _fat_page_data
        .globl  _fat_page_set
        .globl  _fat_port_shadow
        .globl  fat_page_enter
        .globl  fat_page_leave

DIR_MAX   .equ  2047
DIR_KEY   .equ  5               ; знаков имени в ключе
DATA_END  .equ  0x8000          ; конец страниц данных
CP_STEP   .equ  64              ; записей между отметками обхода
CP_MAX    .equ  32              ; отметок у области: DIR_MAX / CP_STEP
CP_SIZE   .equ  10
ATTR_DIR  .equ  0x10

        .include "fw_ports.inc"

        .area   _DATA

_fat_dir_count::.ds     2       ; сколько записей в области
_fat_dir_full:: .ds     1       ; 1 - каталог уложился не весь
_fat_dir_hook:: .ds     2       ; 0 или подпрограмма приложения перед записью
_fat_dir_room:: .ds     2       ; 0 или подпрограмма приложения: места нет
_fat_dir_endpos::.ds    8       ; место обхода в конце каталога
_fat_tab_dir::  .ds     1       ; область: 0 - растёт вверх, 1 - вниз
_fat_tab_doff:: .ds     2       ; край данных области: куда ляжет запись
_fat_tab_lim::  .ds     2       ; край чужой области
_fat_tab_slots::.ds     2       ; сколько указателей области можно занять
_fat_cp_tab::   .ds     2       ; 0 или CP_MAX отметок по CP_SIZE байт
_fat_cp_n::     .ds     1       ; сколько отметок поставлено
_fat_key_diff:: .ds     1       ; 0 - ключи отрезка равны его первому
fd_cp_left:     .ds     1       ; записей до следующей отметки обхода
fd_len:         .ds     2       ; длина записи: 9 и имя с нулём
fd_start:       .ds     2       ; место записи
fd_new:         .ds     2       ; край данных после неё

        .area   _CODE

;; Одна область на всё место, без отметок и без _fat_dir_room. Портит A, HL.
_fat_tab_reset::
        xor     a
        ld      (_fat_tab_dir), a
        ld      h, a
        ld      l, a
        ld      (_fat_cp_tab), hl
        ld      (_fat_dir_room), hl
        ld      hl, #DATA_END
        ld      (_fat_tab_lim), hl
        ld      hl, #DIR_MAX
        ld      (_fat_tab_slots), hl
        ;; переходим к _fat_tab_clear

;; Пустая область _fat_tab_dir. Портит A, HL.
_fat_tab_clear::
        xor     a
        ld      (_fat_dir_full), a
        ld      (_fat_cp_n), a
        ld      h, a
        ld      l, a
        ld      (_fat_dir_count), hl
        ld      a, (_fat_tab_dir)
        or      a
        jr      z, ftc_doff
        ld      hl, #DATA_END
ftc_doff:
        ld      (_fat_tab_doff), hl
        ret

;; Прочитать открытый каталог в область целиком.
;;
;; Каталог должен быть уже открыт (_fat_dir_open). Выход: CY=0;
;; _fat_dir_count - сколько записей, _fat_dir_full = 1 - влезло не всё,
;; иначе в _fat_dir_endpos - место конца. CY=1 - карта не ответила.
;; Портит всё, кроме IX; _fat_clus, _fat_lba.
_fat_dir_load::
        call    _fat_tab_clear
;; То же, но в область дописать: каталог дочитывается с места, куда встал
;; _fat_dir_seek.
_fat_dir_cont::
        ;; Записей до следующей отметки: _fat_cp_n * CP_STEP - уже уложено.
        ld      a, (_fat_cp_n)
        ld      l, a
        ld      h, #0
        ld      b, #6           ; * CP_STEP
fdl_step:
        add     hl, hl
        djnz    fdl_step
        ld      de, (_fat_dir_count)
        or      a
        sbc     hl, de
        ld      a, l
        ld      (fd_cp_left), a
fdl_next:
        call    fdl_mark
        ld      hl, (_fat_dir_hook)
        ld      a, h
        or      l
        call    nz, fdl_hook
        call    _fat_dir_next
        ret     c
        or      a
        jr      z, fdl_end

        ;; Метку тома пропускаем, "." и ".." оставляем навигатору.
        ld      a, (_fat_ent_attr)
        and     #ATTR_VOLUME
        jr      nz, fdl_next

        call    _fat_tab_add
        jr      c, fdl_full
        ld      hl, #fd_cp_left
        dec     (hl)
        jr      fdl_next
fdl_full:
        ;; Не влезло - дальше складывать некуда, но то, что уже собрано,
        ;; годится.
        ld      a, #1
        ld      (_fat_dir_full), a
        or      a
        ret
fdl_end:
        ld      de, #_fat_dir_endpos
        call    _fat_dir_tell
        or      a
        ret

fdl_hook:
        jp      (hl)

;; Отметка обхода, когда счётчик fd_cp_left дошёл до нуля (записей ровно
;; _fat_cp_n * CP_STEP). Без таблицы и с полной таблицей счётчик идёт
;; вхолостую.
fdl_mark:
        ld      a, (fd_cp_left)
        or      a
        ret     nz
        ld      hl, (_fat_cp_tab)
        ld      a, h
        or      l
        ret     z
        ld      a, (_fat_cp_n)
        cp      #CP_MAX
        ret     nc
        ;; Отметка номер _fat_cp_n - по _fat_cp_tab + n * 10.
        ld      a, (_fat_cp_n)
        ld      e, a
        ld      d, #0
        ex      de, hl
        ld      b, h
        ld      c, l
        add     hl, hl
        add     hl, hl
        add     hl, bc
        add     hl, hl
        add     hl, de
        ld      de, (_fat_tab_doff)
        ld      (hl), e
        inc     hl
        ld      (hl), d
        inc     hl
        ex      de, hl
        call    _fat_dir_tell
        ld      hl, #_fat_cp_n
        inc     (hl)
        ld      a, #CP_STEP
        ld      (fd_cp_left), a
        ret

;; Добавить в область запись из _fat_ent_*; _fat_ent_end стоит на нуле в
;; конце имени (его ставит _fat_dir_next). CY=1 - места нет. Окно 0xC000 на
;; выходе то же, что на входе. Портит всё, кроме IX.
_fat_tab_add::
        ld      hl, (_fat_dir_count)
        ld      de, (_fat_tab_slots)
        or      a
        sbc     hl, de
        jp      nc, fta_noroom

        ;; Длина записи: поля и имя с нулём - по концу имени.
        ld      hl, (_fat_ent_end)
        ld      de, #_fat_ent_attr - 1
        or      a
        sbc     hl, de
        ld      b, h
        ld      c, l
        ld      (fd_len), bc

        ;; Место [начало, начало + длина): вверх - с края данных, вниз -
        ;; кончая им. Через границу страницы - за неё.
        ld      a, (_fat_tab_dir)
        or      a
        jr      nz, fta_down
        ld      de, (_fat_tab_doff)     ; начало
        ld      h, d
        ld      l, e
        add     hl, bc
        dec     hl                      ; последний байт
        ld      a, h
        xor     d
        and     #0x40
        jr      z, fta_up_end
        ld      a, d
        and     #0xC0
        add     a, #0x40
        ld      d, a
        ld      e, #0
fta_up_end:
        ld      h, d
        ld      l, e
        add     hl, bc                  ; конец
        ld      (fd_new), hl
        push    de
        ex      de, hl
        ld      hl, (_fat_tab_lim)
        or      a
        sbc     hl, de                  ; край чужой - конец
        pop     de
        jp      c, fta_noroom
        jr      fta_write
fta_down:
        ld      hl, (_fat_tab_doff)     ; конец
        or      a
        sbc     hl, bc
        jp      c, fta_noroom
        ex      de, hl                  ; DE - начало
        ld      hl, (_fat_tab_doff)
        dec     hl                      ; последний байт
        ld      a, h
        xor     d
        and     #0x40
        jr      z, fta_down_lim
        ld      a, h
        and     #0xC0
        ld      h, a
        ld      l, #0                   ; конец - граница страницы
        or      a
        sbc     hl, bc
        jp      c, fta_noroom
        ex      de, hl
fta_down_lim:
        ld      (fd_new), de
        ld      hl, (_fat_tab_lim)
        ex      de, hl
        or      a
        sbc     hl, de                  ; начало - край чужой
        jr      c, fta_noroom
        ld      de, (fd_new)

fta_write:
        ;; DE - начало записи.
        ld      (fd_start), de
        ld      a, d
        rlca
        rlca
        and     #1
        ld      l, a
        ld      h, #0
        push    de
        ld      de, #_fat_page_data
        add     hl, de
        ld      a, (hl)
        pop     de
        call    fat_page_enter
        ld      a, d
        or      #0xC0
        ld      d, a
        ld      hl, #_fat_ent_attr
        ld      bc, (fd_len)
        ldir
        ld      hl, (fd_new)
        ld      (_fat_tab_doff), hl

        ;; Указатель.
        ld      a, (_fat_page_dir)
        call    _fat_page_set
        ld      hl, (_fat_dir_count)
        call    fat_slot
        ld      de, (fd_start)
        ld      (hl), e
        inc     hl
        ld      (hl), d
        inc     hl

        ;; Класс: каталоги вперёд файлов, в каждой группе имена с точки
        ;; первыми - знаки ниже точки ($, !, #) иначе ставили бы каталог
        ;; над ними.
        ld      c, #0
        ld      a, (_fat_ent_attr)
        and     #ATTR_DIR
        jr      nz, fta_dir
        ld      c, #2
fta_dir:
        ld      a, (_fat_ent_name)
        cp      #0x2E           ; '.'
        jr      z, fta_dot
        inc     c
fta_dot:
        ld      (hl), c
        inc     hl

        ;; Ключ: первые знаки имени в одном регистре, хвост нулями.
        ld      de, #_fat_ent_name
        ld      b, #DIR_KEY
fta_key:
        ld      a, (de)
        or      a
        jr      z, fta_pad      ; имя кончилось: DE стоит на нуле
        inc     de
        cp      #0x61
        call    nc, fat_fold    ; ниже строчных приводить нечего
fta_pad:
        ld      (hl), a
        inc     hl
        djnz    fta_key

        ld      hl, (_fat_dir_count)
        inc     hl
        ld      (_fat_dir_count), hl
        call    fat_page_leave
        or      a
        ret

        ;; Места нет: спросить приложение, освободит ли.
fta_noroom:
        ld      hl, (_fat_dir_room)
        ld      a, h
        or      l
        scf
        ret     z
        call    fdl_hook
        or      a
        scf
        ret     z
        jp      _fat_tab_add

;; HL = номер записи области -> HL = адрес указателя. Портит A, DE.
fat_slot:
        add     hl, hl
        add     hl, hl
        add     hl, hl
        ld      a, (_fat_tab_dir)
        or      a
        jr      nz, fs_down
        ld      de, #0xC000
        add     hl, de
        ret
fs_down:
        ex      de, hl
        ld      hl, #0xFFF0
        or      a
        sbc     hl, de
        ret

;; Запись номер HL области: HL - её адрес, её страница данных включена,
;; прежнее окно запомнено - вернуть его fat_page_leave. Номер не
;; проверяется. Портит A, BC, DE.
_fat_tab_rec::
        push    hl
        ld      a, (_fat_page_dir)
        call    fat_page_enter
        pop     hl
        call    fat_slot
        ld      e, (hl)
        inc     hl
        ld      d, (hl)
        ld      a, d
        rlca
        rlca
        and     #1
        ld      c, a
        ld      b, #0
        ld      hl, #_fat_page_data
        add     hl, bc
        ld      a, (hl)
        call    _fat_page_set
        ld      a, d
        or      #0xC0
        ld      h, a
        ld      l, e
        ret

;; Ключи отрезка указателей заново - по 5 знакам имени с заданного места:
;; регистр приведён, за концом имени нули. Класс не трогается.
;;
;; Вход: HL - первый указатель по адресу, B - сколько (не ноль), A - с
;; какого знака имени, C не ноль - отрезок новый: ключ его первого
;; указателя - образец. Имя каждой записи не короче A знаков. Страница
;; каталога включена и на выходе включена.
;; Выход: HL - за последним указателем; _fat_key_diff = 0 - все ключи с
;; начала отрезка равны образцу. Портит A, BC, DE.
;;
;; Значения порта страниц, смещение имени, образец и сам ключ вписываются
;; в операнды команд цикла.

;; Знак имени - в ключ и в сравнение с образцом. HL - имя, D копит отличия.
        .macro  KCH n
        ld      a, (hl)
        or      a
        jr      z, fk_s'n               ; имя кончилось: дальше нули
        inc     hl
        cp      #0x61
        jr      c, fk_s'n
        cp      #0x7B
        jr      c, fk_l'n
        call    fat_fold
        jr      fk_s'n
fk_l'n:
        sub     #0x20
fk_s'n:
        ld      (fk_w'n), a
fk_r'n = . + 1
        xor     #0
        or      d
        ld      d, a
        .endm

        .macro  KREF n
        ld      a, (fk_w'n)
        ld      (fk_r'n), a
        .endm

_fat_tab_keys::
        add     a, #FAT_ENT_HDR
        ld      (fk_ofs), a
        ld      a, #0
        adc     a, a
        ld      (fk_ofs + 1), a
        push    bc
        call    fat_tab_ports
        ld      (fk_pgd), a
        ld      a, d
        ld      (fk_pg0), a
        ld      a, e
        ld      (fk_pg1), a
        pop     bc
        ld      e, b                    ; E - счётчик указателей
        ld      a, c
        or      a
        jr      z, fk_same
        ;; Новый отрезок: ключ первого указателя - образец.
        push    de
        ld      e, #1
        call    fk_run
        KREF    0
        KREF    1
        KREF    2
        KREF    3
        KREF    4
        pop     de
        xor     a
        ld      (_fat_key_diff), a
        dec     e
        ret     z
fk_same:
        ld      a, (_fat_key_diff)
        ld      d, a
        ;; идём в fk_run

;; E указателей с HL.
fk_run:
        push    hl
        ld      a, (hl)
        inc     l
        ld      h, (hl)
        ld      l, a                    ; HL - место записи
        bit     6, h
fk_pg0 = . + 1
        ld      a, #0
        jr      z, fk_page
fk_pg1 = . + 1
        ld      a, #0
fk_page:
        ld      bc, #PORT_7FFD
        ld      (_fat_port_shadow), a
        out     (c), a
        ld      a, h
        or      #0xC0
        ld      h, a
fk_ofs = . + 1
        ld      bc, #FAT_ENT_HDR
        add     hl, bc                  ; имя с нужного знака
        KCH     0
        KCH     1
        KCH     2
        KCH     3
        KCH     4
fk_pgd = . + 1
        ld      a, #0
        ld      bc, #PORT_7FFD
        ld      (_fat_port_shadow), a
        out     (c), a
        pop     hl
        inc     l
        inc     l
        inc     l                       ; ключ указателя
fk_w0 = . + 1
        ld      (hl), #0
        inc     l
fk_w1 = . + 1
        ld      (hl), #0
        inc     l
fk_w2 = . + 1
        ld      (hl), #0
        inc     l
fk_w3 = . + 1
        ld      (hl), #0
        inc     l
fk_w4 = . + 1
        ld      (hl), #0
        inc     hl                      ; следующий указатель
        dec     e
        jp      nz, fk_run
        ld      a, d
        ld      (_fat_key_diff), a
        ret

;; Значения порта 0x7FFD для окна 0xC000: D, E - страницы данных 0 и 1,
;; A - страница каталога. Портит B.
fat_tab_ports:
        ld      a, (_fat_port_shadow)
        and     #0xFF - P7FFD_PAGE_MASK
        ld      b, a
        ld      a, (_fat_page_data)
        and     #P7FFD_PAGE_MASK
        or      b
        ld      d, a
        ld      a, (_fat_page_data + 1)
        and     #P7FFD_PAGE_MASK
        or      b
        ld      e, a
        ld      a, (_fat_page_dir)
        and     #P7FFD_PAGE_MASK
        or      b
        ret

;; Найти запись области среди BC записей подряд, начиная с номера HL
;; (номера не проверяются): A = 0 - с кластером _fat_ent_clus, иначе - с
;; именем на знак A (знак имени приводится fat_fold).
;;
;; Выход: CY=0, HL - номер записи; CY=1 - такой нет. Окно 0xC000 на выходе
;; то же, что на входе. Портит всё, кроме IX.
;;
;; Записи целиком не читаются: по указателю включается страница записи,
;; проверяется поле, возвращается страница каталога.
_fat_tab_find::
        ld      de, #ftf_clus
        or      a
        jr      z, ftf_mode
        ld      (ftf_chr), a
        ld      de, #ftf_name
ftf_mode:
        ld      (ftf_test), de
        push    bc
        push    hl
        ld      a, (_fat_page_dir)
        call    fat_page_enter
        call    fat_tab_ports
        ld      (ftf_pgd), a
        ld      a, d
        ld      (ftf_pg0), a
        ld      a, e
        ld      (ftf_pg1), a
        ld      hl, #8
        ld      a, (_fat_tab_dir)
        or      a
        jr      z, ftf_step_set
        ld      hl, #-8
ftf_step_set:
        ld      (ftf_step), hl
        pop     hl
        call    fat_slot
        pop     bc
ftf_loop:                       ; HL - указатель, BC - сколько осталось
        ld      a, b
        or      c
        jr      z, ftf_none
        push    bc
        push    hl
        ld      e, (hl)
        inc     l
        ld      d, (hl)
        bit     6, d
ftf_pg0 = . + 1
        ld      a, #0
        jr      z, ftf_page
ftf_pg1 = . + 1
        ld      a, #0
ftf_page:
        ld      bc, #PORT_7FFD
        ld      (_fat_port_shadow), a
        out     (c), a
        ld      a, d
        or      #0xC0
        ld      h, a
        ld      l, e                    ; HL - запись
ftf_test = . + 1
        call    0                       ; Z - она
ftf_pgd = . + 1
        ld      a, #0
        ld      bc, #PORT_7FFD
        ld      (_fat_port_shadow), a
        out     (c), a
        pop     hl
        pop     bc
        jr      z, ftf_found
ftf_step = . + 1
        ld      de, #0
        add     hl, de
        dec     bc
        jr      ftf_loop
ftf_none:
        call    fat_page_leave
        scf
        ret
ftf_found:
        ;; Номер записи - по адресу её указателя.
        ld      a, (_fat_tab_dir)
        or      a
        jr      nz, ftf_down
        ld      a, h
        sub     #0xC0
        ld      h, a
        jr      ftf_index
ftf_down:
        ex      de, hl
        ld      hl, #0xFFF0
        sbc     hl, de
ftf_index:
        srl     h
        rr      l
        srl     h
        rr      l
        srl     h
        rr      l
        call    fat_page_leave
        or      a
        ret

;; Проверки _fat_tab_find: HL - запись, Z - подходит.
ftf_clus:
        inc     hl
        ld      de, #_fat_ent_clus
        ld      b, #4
ftf_clus_byte:
        ld      a, (de)
        cp      (hl)
        ret     nz
        inc     hl
        inc     de
        djnz    ftf_clus_byte
        ret
ftf_name:
        ld      bc, #FAT_ENT_HDR
        add     hl, bc
        ld      a, (hl)
        cp      #0x61
        call    nc, fat_fold
ftf_chr = . + 1
        cp      #0
        ret

;; Достать запись номер HL в _fat_ent_*, туда же, куда кладёт обход
;; каталога.
;;
;; CY=1 - такой записи нет.
_fat_dir_get::
        ld      de, (_fat_dir_count)
        ld      a, l
        sub     e
        ld      a, h
        sbc     a, d
        ccf
        ret     c
        call    _fat_tab_rec

        ;; Поля, затем имя до нуля.
        ld      de, #_fat_ent_attr
        ld      bc, #FAT_ENT_HDR
        ldir
fdg_name:
        ld      a, (hl)
        ld      (de), a
        inc     hl
        inc     de
        or      a
        jr      nz, fdg_name

        call    fat_page_leave
        or      a
        ret

;; Регистр вверх: a-z, а-п (0xA0..0xAF) на 0x20; р-я (0xE0..0xEF) на 0x50.
;; Имена приходят и длинные (регистр как у пользователя), и 8.3 (всегда
;; заглавные): без приведения список разъехался бы на две группы. Портит
;; только A и флаги.
fat_fold:
        cp      #0x61
        ret     c
        cp      #0x7B
        jr      c, ff_20
        cp      #0xA0
        ret     c
        cp      #0xB0
        jr      c, ff_20
        cp      #0xE0
        ret     c
        cp      #0xF0
        ret     nc
        sub     #0x50
        ret
ff_20:
        sub     #0x20
        ret
