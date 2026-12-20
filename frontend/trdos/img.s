;; img.s - каталог образа TR-DOS (TRD, SCL) в таблицу каталога.
;;
;; Файл образа открывается в навигаторе каталогом: его файлы - участки
;; образа. Каталог образа читается секторами первого кластера мимо
;; открытого файла (тот занят играющим треком) и ложится в таблицу
;; каталога в виде записей FAT: в поле кластера - начало файла в образе,
;; в поле размера - его длина.
;;
;; На Си - 1.2 КБ из-за 32-битной арифметики SDCC.

        .module img
        .globl  _img_load
        .globl  _img_is_image
        .globl  _img_play
        .globl  _img_seek
        .globl  _img_odd
        .globl  _fw_clus_read
        .globl  _fw_seek
        .globl  _fat_ent_clus
        .globl  _fw_dir_page
        .globl  _fat_spc
        .globl  _fat_page_dir
        .globl  _fat_port_shadow
        .globl  _fat_dir_count
        .globl  _fat_sec_buf

        .include "../z80_fw/fw_ports.inc"

DIR_FIRST .equ  0xC004
DIR_INDEX .equ  0xFFFE

;; Запись каталога TR-DOS: имя 8, тип, параметр, длина в байтах (слово),
;; длина в секторах, первый сектор и дорожка. У SCL в заголовке за
;; "SINCLAIR" - число файлов.
TRD_TYPE  .equ  8
TRD_LEN   .equ  11
TRD_SECS  .equ  13
TRD_SEC   .equ  14
TRD_TRACK .equ  15
SCL_COUNT .equ  8
;; Запись таблицы каталога (fw.h): размер - со смещения TAB_SIZE (после
;; атрибута и кластера); разряд пары в атрибуте.
TAB_SIZE  .equ  5
ATTR_PAIR_BIT .equ 6

        .area   _DATA

;; Кластер и размер файла образа - подряд, как _fat_ent_clus и _fat_ent_size.
img_clus:       .ds     4
img_size:       .ds     4
_img_base::     .ds     4       ; начало играющего в открытом файле
_img_odd::      .ds     1       ; не 0 - _img_base не на границе сектора карты
img_sec:        .ds     1       ; какой сектор кластера в _fat_sec_buf
img_bad:        .ds     1       ; 1 - каталог не прочитался
img_tab:        .ds     2       ; куда ляжет следующая запись таблицы
img_at:         .ds     4       ; начало файла в образе
img_ent:        .ds     16      ; запись каталога TR-DOS
;; Прошлая запись в таблице - для пары X1 и X2 (img_pair).
prev_name:      .ds     9       ; имя и тип
prev_secs:      .ds     1
prev_end:       .ds     4       ; конец: начало + секторы * 256
prev_rec:       .ds     2       ; она в таблице
        ;; img_load копирует кластер и размер одним LDIR, img_play чистит
        ;; _img_base и _img_odd одним LDIR.
        .ifne   (img_size - img_clus - 4) | (_img_odd - _img_base - 4)
        .error  1
        .endif

        .area   _CODE

;; u8 img_load(void)
;;
;; Каталог образа - файла из _fat_ent_* - в таблицу каталога, первой -
;; "..". Каталог обязан лечь в первый кластер. Выход: A = 0 - получилось.
_img_load::
        ld      hl, #_fat_ent_clus
        ld      de, #img_clus
        ld      bc, #8
        ldir
        ld      a, #0xFF
        ld      (img_sec), a
        xor     a
        ld      (img_bad), a
        ld      (prev_name + 8), a
        ld      (prev_secs), a
        ld      h, a
        ld      l, a
        ld      (_fat_dir_count), hl
        ld      (img_at), hl
        ld      (img_at + 2), hl
        ld      hl, #DIR_FIRST
        ld      (img_tab), hl
        ld      a, (_fat_port_shadow)
        and     #P7FFD_PAGE_MASK
        push    af              ; прежняя страница окна
        ld      a, (_fat_page_dir)
        call    _fw_dir_page

        ld      a, #0x10        ; ".." - каталог
        ld      bc, #0
        call    tab_put

        ld      hl, #0
        ld      b, #9
        call    img_read
        ld      hl, #img_ent
        ld      de, #il_scl
        ld      b, #8
il_cmp:
        ld      a, (de)
        cp      (hl)
        jr      nz, il_trd
        inc     hl
        inc     de
        djnz    il_cmp

        ;; SCL: число файлов, записи по 14 байт, данные подряд за ними с
        ;; 9 + n * 14.
        ld      a, (img_ent + SCL_COUNT)
        or      a
        jp      z, il_done
        ld      b, a
        ld      c, a
        ld      hl, #9
        ld      de, #14
il_scl_data:
        add     hl, de
        djnz    il_scl_data
        ld      (img_at), hl
        ld      b, c
        ld      hl, #9
il_scl_next:
        push    bc
        push    hl
        ld      b, #14
        call    img_read
        call    img_entry
        ;; Следующий файл - через столько секторов по 256 байт.
        ld      a, (img_ent + TRD_SECS)
        ld      hl, #img_at + 1
        add     a, (hl)
        ld      (hl), a
        inc     hl
        jr      nc, il_scl_nc
        inc     (hl)
il_scl_nc:
        pop     hl
        ld      de, #14
        add     hl, de
        pop     bc
        djnz    il_scl_next
        jr      il_done

        ;; TRD: с начала образа 128 записей по 16 байт до нулевой, 1 в
        ;; начале - удалённый файл. Служебный сектор (0x800) в первом
        ;; кластере - на 0xE7 обязан быть байт 0x10.
il_trd:
        ld      a, (_fat_spc)
        cp      #5
        jr      c, il_trd_cat
        ld      hl, #0x08E7
        ld      b, #1
        call    img_read
        ld      a, (img_ent)
        cp      #0x10
        jr      nz, il_bad
il_trd_cat:
        ld      hl, #0
il_trd_next:
        push    hl
        ld      b, #16
        call    img_read
        ld      a, (img_ent)
        or      a
        jr      z, il_trd_end
        dec     a
        jr      z, il_trd_skip
        ;; Начало: (дорожка * 16 + сектор) * 256.
        ld      a, (img_ent + TRD_TRACK)
        ld      l, a
        ld      h, #0
        add     hl, hl
        add     hl, hl
        add     hl, hl
        add     hl, hl
        ld      a, (img_ent + TRD_SEC)
        ld      e, a
        ld      d, #0
        add     hl, de
        ld      (img_at + 1), hl
        xor     a
        ld      (img_at), a
        ld      (img_at + 3), a
        call    img_entry
il_trd_skip:
        pop     hl
        ld      de, #16
        add     hl, de
        ld      a, h
        cp      #0x08
        jr      c, il_trd_next
        jr      il_done
il_trd_end:
        pop     hl
        jr      il_done
il_bad:
        ld      a, #1
        ld      (img_bad), a
il_done:
        pop     af
        call    _fw_dir_page
        ld      a, (img_bad)
        ret

il_scl: .ascii  "SINCLAIR"

;; B байт каталога образа с HL в img_ent. Чужой кластеру сектор или сбой
;; карты - img_bad. Запрос внутри сектора карты (записи TRD) - одна проверка
;; сектора и LDIR; через границу 512 (записи SCL) - по байту.
img_read:
        ld      a, h
        and     #1
        ld      d, a
        ld      e, l            ; DE - смещение в секторе
        ld      a, b
        dec     a
        add     a, e
        ld      a, d
        adc     a, #0
        cp      #2              ; последний байт за сектором
        jr      nc, ir_slow
        push    bc
        push    de
        call    ir_sector
        pop     hl
        ld      de, #_fat_sec_buf
        add     hl, de
        pop     bc
        ld      c, b
        ld      b, #0
        ld      de, #img_ent
        ldir
        ret
ir_slow:
        ld      de, #img_ent
ir_next:
        push    bc
        push    de
        push    hl
        call    ir_sector
        pop     hl
        push    hl
        ld      a, h
        and     #1
        ld      h, a
        ld      de, #_fat_sec_buf
        add     hl, de
        ld      a, (hl)
        pop     hl
        pop     de
        ld      (de), a
        inc     de
        inc     hl
        pop     bc
        djnz    ir_next
        ret

;; Сектор карты с байтом H:L образа - в _fat_sec_buf, чтение только при
;; смене. Портит A, DE, HL и всё, что портит _fw_clus_read.
ir_sector:
        ld      a, h
        srl     a
        ld      hl, #img_sec
        cp      (hl)
        ret     z
        ld      (hl), a
        ld      hl, #_fat_spc
        cp      (hl)
        jr      nc, ir_bad
        ld      de, #_fat_sec_buf
        call    _fw_clus_read
        or      a
        ret     z
ir_bad:
        ld      a, #1
        ld      (img_bad), a
        ret

;; Пара TurboSound двумя файлами: X1 и X2 типа m или p подряд в образе,
;; имена разнятся одним знаком 1 и 2. Длина X1 растягивается до конца X2:
;; плата находит второй модуль PT3 на границе сектора и сверяет
;; заголовки. X1 - с меткой FW_ATTR_PAIR: X2 за ней автопереход
;; пропускает, если плата сыграла пару. X2 остаётся в каталоге.
;; Запись в img_ent - в prev_*. BC сохраняется.
img_pair:
        push    bc
        ld      a, (img_ent + TRD_TYPE)
        or      #0x20
        cp      #0x6D           ; 'm'
        jr      z, pr_name
        cp      #0x70           ; 'p'
        jr      nz, pr_save
pr_name:
        ld      hl, #prev_name
        ld      de, #img_ent
        ld      bc, #0x0900     ; B - имя и тип, C - отличий
pr_cmp:
        ld      a, (de)
        cp      (hl)
        jr      z, pr_same
        cp      #0x32           ; '2'
        jr      nz, pr_save
        ld      a, (hl)
        cp      #0x31           ; '1'
        jr      nz, pr_save
        inc     c
pr_same:
        inc     hl
        inc     de
        djnz    pr_cmp
        dec     c
        jr      nz, pr_save
        call    at_is_prev_end
        jr      nz, pr_save
        ;; Длина X1: её секторы и длина X2.
        pop     bc
        push    bc
        ld      hl, (prev_rec)
        set     ATTR_PAIR_BIT, (hl) ; FW_ATTR_PAIR
        ld      de, #TAB_SIZE
        add     hl, de
        ld      (hl), c
        inc     hl
        ld      a, (prev_secs)
        add     a, b
        ld      (hl), a
        inc     hl
        ld      a, #0
        adc     a, a
        ld      (hl), a
pr_save:
        ld      hl, #img_ent
        ld      de, #prev_name
        ld      bc, #9
        ldir
        ld      a, (img_ent + TRD_SECS)
        ld      (de), a         ; prev_secs
        inc     de
        ld      hl, #img_at
        ld      c, #4
        ldir
        ld      hl, (img_tab)
        ld      (prev_rec), hl
        pop     bc
        ;; дальше - prev_end_add_a

;; prev_end += A секторов (A * 256). Портит A, HL.
prev_end_add_a:
        ld      hl, #prev_end + 1
        add     a, (hl)
        ld      (hl), a
        ret     nc
        inc     hl
        inc     (hl)
        ret     nz
        inc     hl
        inc     (hl)
        ret

;; Z - запись в img_ent начинается там, где кончилась прошлая: img_at ==
;; prev_end. Портит A, B, DE, HL.
at_is_prev_end:
        ld      hl, #prev_end
        ld      de, #img_at
        ld      b, #4
ape_loop:
        ld      a, (de)
        cp      (hl)
        ret     nz
        inc     hl
        inc     de
        djnz    ape_loop
        ret

;; Хвост файла: Z-Player делит модуль длиннее 255 секторов на файлы одного
;; имени, хвосты - с типом 0, 1, 2... (monsterc.m и monsterc.0). Запись в
;; img_ent - хвост прошлой записи таблицы, если имя то же, тип - цифра,
;; прошлый кусок ровно 255 секторов и кончается там, где начинается этот.
;; Тогда её длина BC прибавляется к прошлой записи, а сама она в таблицу
;; не идёт. Выход: Z - склеено. BC сохраняется.
img_cont:
        push    bc
        ld      a, (prev_secs)
        inc     a               ; 255 -> 0
        jr      nz, ic_no
        ld      a, (img_ent + TRD_TYPE)
        sub     #0x30
        cp      #10
        jr      nc, ic_no
        ld      hl, #prev_name
        ld      de, #img_ent
        ld      b, #8
ic_name:
        ld      a, (de)
        cp      (hl)
        jr      nz, ic_no
        inc     hl
        inc     de
        djnz    ic_name
        call    at_is_prev_end
        jr      nz, ic_no
        ;; Длина записи += BC; прошлым куском становится этот.
        pop     bc
        push    bc
        ld      hl, (prev_rec)
        ld      de, #TAB_SIZE
        add     hl, de
        ld      a, (hl)
        add     a, c
        ld      (hl), a
        inc     hl
        ld      a, (hl)
        adc     a, b
        ld      (hl), a
        inc     hl
        ld      a, (hl)
        adc     a, #0
        ld      (hl), a
        inc     hl
        ld      a, (hl)
        adc     a, #0
        ld      (hl), a
        ld      a, (img_ent + TRD_SECS)
        ld      (prev_secs), a
        call    prev_end_add_a
ic_yes:
        pop     bc
        xor     a               ; Z - склеено
        ret
ic_no:
        pop     bc
        or      #1              ; NZ
        ret

;; Файл из записи в img_ent, начало в img_at. Секторов на 13, длина
;; байтами на 11: она точнее, если лежит в последнем секторе (по концу
;; файла плата узнаёт пару модулей PT3). Пустой или за концом образа - мимо.
img_entry:
        ld      a, (img_ent + TRD_SECS)
        or      a
        ret     z
        ld      b, a
        ld      c, #0
        ld      hl, (img_ent + TRD_LEN)
        ld      a, h
        or      l
        jr      z, ie_len
        dec     hl
        ld      a, h
        inc     a
        cp      b
        jr      nz, ie_len
        inc     hl
        ld      b, h
        ld      c, l
ie_len:
        ;; img_at + BC <= img_size.
        ld      hl, (img_size)
        ld      de, (img_at)
        or      a
        sbc     hl, de
        ex      de, hl
        ld      hl, (img_size + 2)
        push    bc
        ld      bc, (img_at + 2)
        sbc     hl, bc
        pop     bc
        ret     c
        ex      de, hl
        sbc     hl, bc
        jr      nc, ie_put
        ld      a, d
        or      e
        ret     z
ie_put:
        call    img_cont
        ret     z
        call    img_pair
        xor     a
        ;; провал в tab_put

;; Запись таблицы: A - атрибуты (0x10 - ".."), img_at - начало, BC - длина.
;; Имя файла - 8 знаков img_ent без хвостовых пробелов, точка, тип.
;; Страница таблицы включена; больше 256 записей по 21 байту не бывает.
tab_put:
        push    bc
        push    af
        ld      hl, (_fat_dir_count)
        inc     hl
        ld      (_fat_dir_count), hl
        dec     hl
        add     hl, hl
        ex      de, hl
        ld      hl, #DIR_INDEX
        or      a
        sbc     hl, de
        ld      de, (img_tab)
        ld      (hl), e
        inc     hl
        ld      (hl), d
        pop     af
        ld      (de), a
        inc     de
        ld      hl, #img_at
        ld      bc, #4
        ldir
        pop     hl
        ex      de, hl
        ld      (hl), e
        inc     hl
        ld      (hl), d
        inc     hl
        ld      (hl), b         ; B = 0 после LDIR: старшие байты длины
        inc     hl
        ld      (hl), b
        inc     hl
        ex      de, hl
        or      a
        ld      a, #0x2E        ; '.'
        jr      z, tp_name
        ld      (de), a
        inc     de
        ld      (de), a
        inc     de
        jr      tp_end
tp_name:
        ld      hl, #img_ent
        ld      bc, #8
        ldir
        ld      b, #8
tp_trim:
        dec     de
        ld      a, (de)
        cp      #0x20
        jr      nz, tp_kept
        djnz    tp_trim
        jr      tp_dot
tp_kept:
        inc     de
tp_dot:
        ld      a, #0x2E
        ld      (de), a
        inc     de
        ld      a, (img_ent + TRD_TYPE)
        ld      (de), a
        inc     de
tp_end:
        xor     a
        ld      (de), a
        inc     de
        ld      (img_tab), de
        ret

;; void img_play(bool_t in_img) - запись в _fat_ent_* к открытию на игру.
;; Вход: A = 1 - запись из каталога образа: её начало уходит в _img_base, в
;; _fat_ent_* встаёт сам образ. A = 0 - обычный файл, _img_base = 0.
_img_play::
        ld      de, #_img_base
        or      a
        jr      nz, ip_img
        ld      h, d
        ld      l, e
        ld      (hl), a
        inc     de
        ld      bc, #4
        ldir                    ; _img_base и _img_odd - нули
        ret
ip_img:
        ld      hl, #_fat_ent_clus
        ld      bc, #4
        ldir
        ld      hl, #img_clus
        ld      de, #_fat_ent_clus
        ld      bc, #8
        ldir
        ld      a, (_img_base + 1)
        and     #1
        ld      hl, #_img_base
        or      (hl)
        ld      (_img_odd), a
        ret

;; void img_seek(u32 off) - fw_seek(_img_base + off). SDCC: HL старшее
;; слово, DE младшее.
_img_seek::
        push    hl
        ld      hl, (_img_base)
        add     hl, de
        ex      de, hl
        pop     hl
        ld      bc, (_img_base + 2)
        adc     hl, bc
        jp      _fw_seek

;; bool_t img_is_image(const char *name) - имя кончается на .TRD или .SCL,
;; без учёта регистра. Вход: HL. Выход: A = 1 - да.
_img_is_image::
        ld      de, #0
ii_scan:
        ld      a, (hl)
        or      a
        jr      z, ii_end
        inc     hl
        cp      #0x2E
        jr      nz, ii_scan
        ld      d, h
        ld      e, l
        jr      ii_scan
ii_end:
        ld      a, d
        or      e
        ret     z
        sbc     hl, de          ; CY=0 от or; имя не длиннее 260
        ld      a, l
        cp      #3
        jr      nz, ii_no
        ex      de, hl
        ld      a, (hl)
        or      #0x20
        ld      b, a
        inc     hl
        ld      a, (hl)
        or      #0x20
        ld      c, a
        inc     hl
        ld      a, (hl)
        or      #0x20
        cp      #0x64           ; 'd'
        jr      nz, ii_scl
        ld      a, b
        cp      #0x74           ; 't'
        jr      nz, ii_no
        ld      a, c
        cp      #0x72           ; 'r'
        jr      ii_res
ii_scl:
        cp      #0x6C           ; 'l'
        jr      nz, ii_no
        ld      a, b
        cp      #0x73           ; 's'
        jr      nz, ii_no
        ld      a, c
        cp      #0x63           ; 'c'
ii_res:
        ld      a, #1
        ret     z
ii_no:
        xor     a
        ret
