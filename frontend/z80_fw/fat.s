;; fat.s - FAT32, только чтение.
;;
;; Монтирование, каталог, цепочки кластеров и отрезки файла: BPB
;; разбирается один раз, дальше всё считается от начала FAT и области
;; данных.
;;
;; Ошибка - CY=1.
;;
;; 32-битные числа лежат в памяти младшим байтом вперёд - так их удобнее
;; складывать в цикле. Не путать с полями команд SD, там старший первый.

        .module fat
        .globl  _fat_mount
        .globl  _fat_spc
        .globl  _fat_spc_shift
        .globl  _fat_start
        .globl  _fat_data_start
        .globl  _fat_root_clus
        .globl  _fat_sec_buf
        .globl  _fat_clus_to_lba
        .globl  _fat_clus
        .globl  _fat_lba

        .globl  _fat_next_clus
        .globl  _fat_dir_open
        .globl  _fat_dir_open_root
        .globl  _fat_dir_next
        .globl  _fat_dir_tell
        .globl  _fat_dir_seek
        .globl  _fat_ent_name
        .globl  _fat_ent_attr
        .globl  _fat_ent_clus
        .globl  _fat_ent_size
        .globl  _fat_ent_end

        .globl  _fat_lower
        .globl  _fat_build_extents
        .globl  _fat_ext_count
        .globl  _fat_ext_overflow

        .globl  _sd_read_sector
        .globl  fat_page_enter
        .globl  fat_page_leave

        .include "fw_ports.inc"

;; Сколько отрезков держит страница.
FAT_EXT_MAX .equ (0x4000 - 2) / EXT_LEN

;; Поля загрузочного сектора (BPB), MBR и записи каталога FAT.
BPB_BPS     .equ 11      ; байт в секторе
BPB_SPC     .equ 13      ; секторов в кластере
BPB_RSVD    .equ 14      ; зарезервированных секторов
BPB_NFATS   .equ 16      ; копий FAT
BPB_FATSZ16 .equ 22
BPB_FATSZ32 .equ 36
BPB_ROOT    .equ 44      ; первый кластер корня FAT32
MBR_SIG     .equ 510     ; 0x55 0xAA
MBR_PART    .equ 0x1BE   ; таблица разделов
PART_TYPE   .equ 4
PART_LBA    .equ 8
PART_LEN    .equ 16      ; запись раздела
DE_LEN      .equ 32      ; запись каталога
DE_ATTR     .equ 11
DE_CLUS_HI  .equ 20
DE_CLUS_LO  .equ 26
DE_SIZE     .equ 28
DE_DELETED  .equ 0xE5
ATTR_LFN    .equ 0x0F
LFN_CHKSUM  .equ 13      ; сумма имени 8.3 в записи длинного имени
LFN_MAX     .equ 20      ; частей длинного имени

        .area   _DATA

_fat_sec_buf::                  ; рабочий сектор: BPB и каталоги
        .ds     512

;; Отдельный буфер под сектор FAT: иначе обход цепочки затирал бы сектор
;; каталога, по которому идём. Кэшируется - в секторе 128 записей, почти
;; вся ходьба по цепочке обходится без карты.
fat_tab_buf:     .ds  512
fat_tab_lba:     .ds  4
fat_tab_valid:   .ds  1

_fat_spc::       .ds  1         ; секторов в кластере
_fat_spc_shift:: .ds  1         ; его же log2 - умножение делаем сдвигами
_fat_start::     .ds  4         ; первый сектор FAT
_fat_data_start::.ds  4         ; первый сектор области данных
_fat_root_clus:: .ds  4         ; кластер корневого каталога

;; Вход/выход _fat_clus_to_lba и _fat_next_clus. Рабочие ячейки: их
;; портят и открытие каталога, и чтение его записей, и открытие и чтение
;; файла.
_fat_clus::      .ds  4
_fat_lba::       .ds  4

fat_tmp:         .ds  4

;; С какого сектора начинается том. Ноль - том лежит с начала карты, иначе
;; это начало раздела из таблицы в нулевом секторе.
fat_part_base:   .ds  4
fat_part_ptr:    .ds  2         ; какую запись таблицы разделов смотрим
fat_part_left:   .ds  1

;; -- Состояние обхода каталога --
fat_dir_clus:    .ds  4         ; кластер, чей сектор лежит в буфере
fat_dir_sec:     .ds  1         ; номер сектора внутри кластера
fat_dir_ptr:     .ds  2         ; следующая запись в _fat_sec_buf
fat_dir_left:    .ds  1         ; сколько записей осталось в секторе
fat_io_err:      .ds  1         ; 1 - оборвались из-за карты, а не по концу

;; -- Разобранная запись каталога --
;;
;; Имя всегда в CP866 и с нулём в конце: длинное, если собралось и
;; переводится, иначе 8.3. Имена совпадают с WC.
;;
;; Порядок полей тот же, что у записи таблицы каталога (_fat_dir_load,
;; _fat_dir_get): запись переносится одним ldir.
;;
;; 20 записей длинного имени по 13 символов - предел формата; плюс ноль.
_fat_ent_attr::  .ds  1
_fat_ent_clus::  .ds  4
_fat_ent_size::  .ds  4
_fat_ent_name::  .ds  261
        .ifne   _fat_ent_name - _fat_ent_attr - FAT_ENT_HDR
        .error  1       ; поля записи разошлись с FAT_ENT_HDR (fw_ports.inc)
        .endif

_fat_ent_end::   .ds  2         ; где ноль в конце имени
fat_lfn_sum:     .ds  1         ; контрольная сумма из записей имени
fat_lfn_seq:     .ds  1         ; какую по счёту запись ждём (считаем вниз)
fat_lfn_ok:      .ds  1         ; имя пока собирается без ошибок
fat_lfn_dst:     .ds  2         ; куда легли знаки прошлой части имени

;; -- Построение отрезков --
fat_ext_ptr:     .ds  2         ; куда писать следующий отрезок
fat_ext_first:   .ds  4         ; первый кластер текущего отрезка
fat_ext_run:     .ds  2         ; сколько кластеров в нём уже набралось
fat_ext_expect:  .ds  4         ; при каком следующем отрезок продолжается

_fat_ext_count::    .ds  2      ; сколько отрезков вышло
_fat_ext_overflow:: .ds  1      ; 1 - файл раздроблен сильнее, чем влезает

        .area   _CODE

;; -- 32-битная арифметика над памятью --
;;
;; 4-байтные числа по указателям, младший байт первым: короче, чем таскать
;; значения по регистрам.

;; (HL) += (DE)
m32_add::
        ld      b, #4
        or      a               ; сбросить перенос
m32_add_l:
        ld      a, (de)
        adc     a, (hl)
        ld      (hl), a
        inc     hl
        inc     de
        djnz    m32_add_l
        ret

;; (HL) -= (DE)
m32_sub::
        ld      b, #4
        or      a
m32_sub_l:
        ld      a, (de)
        ld      c, a
        ld      a, (hl)
        sbc     a, c
        ld      (hl), a
        inc     hl
        inc     de
        djnz    m32_sub_l
        ret

;; (HL) -= A
m32_sub_a:
        ld      c, a
        ld      a, (hl)
        sub     c
        ld      (hl), a
        ret     nc              ; заёма нет - старшие байты не трогаем
        ld      b, #3
m32_sub_a_l:
        inc     hl
        ld      a, (hl)
        sbc     a, #0
        ld      (hl), a
        ret     nc
        djnz    m32_sub_a_l
        ret

;; (HL) >>= 1
m32_shr::
        ld      de, #3
        add     hl, de
        or      a
        ld      b, #4
m32_shr_l:
        rr      (hl)
        dec     hl
        djnz    m32_shr_l
        ret

;; (HL) <<= 1
m32_shl:
        or      a
        ld      b, #4
m32_shl_l:
        rl      (hl)
        inc     hl
        djnz    m32_shl_l
        ret

;; Скопировать 4 байта из (DE) в (HL)
m32_copy::
        ld      b, #4
m32_copy_l:
        ld      a, (de)
        ld      (hl), a
        inc     hl
        inc     de
        djnz    m32_copy_l
        ret

;; Обнулить 4 байта по (HL).
m32_zero::
        xor     a
        ld      b, #4
m32_zero_l:
        ld      (hl), a
        inc     hl
        djnz    m32_zero_l
        ret

;; Вход: HL -> 32-битное число в памяти. Выход: DEHL = оно же - в том виде,
;; в каком его ждёт _sd_read_sector.
m32_load_dehl::
        inc     hl
        inc     hl
        inc     hl
        ld      d, (hl)
        dec     hl
        ld      e, (hl)
        dec     hl
        ld      a, (hl)
        dec     hl
        ld      l, (hl)
        ld      h, a
        ret

;; (HL) <<= A, HL сохраняется. A = _fat_spc_shift - кластеры в секторы.
;; Сдвиг в регистрах: число читается и пишется один раз. Портит BC, DE.
m32_shl_n::
        or      a
        ret     z
        ld      b, a
        ld      e, (hl)
        inc     hl
        ld      d, (hl)
        inc     hl
        ld      c, (hl)
        inc     hl
        ld      a, (hl)
m32_shl_n_l:
        sla     e
        rl      d
        rl      c
        rla
        djnz    m32_shl_n_l
        ld      (hl), a
        dec     hl
        ld      (hl), c
        dec     hl
        ld      (hl), d
        dec     hl
        ld      (hl), e
        ret

;; -- Монтирование --
;;
;; Том FAT32 с нулевого сектора или из таблицы разделов: решает BPB,
;; тип раздела ненадёжен и отсеивает только пустые записи. CY=0 успех.
_fat_mount::
        ;; Сектор FAT в кэше принадлежит прежнему тому.
        xor     a
        ld      (fat_tab_valid), a
        ld      hl, #fat_part_base
        call    m32_zero

        ld      de, #0
        ld      hl, #0
        ld      ix, #_fat_sec_buf
        call    _sd_read_sector
        jp      c, fat_mount_fail

        call    fat_check_bpb
        jp      nc, fat_mount_parse

        ;; Не BPB - ищем таблицу разделов; без подписи 0x55AA её нет.
        call    fat_check_sig
        jp      c, fat_mount_fail

        ld      hl, #_fat_sec_buf + MBR_PART
        ld      (fat_part_ptr), hl
        ld      a, #4
        ld      (fat_part_left), a

fat_part_try:
        ld      hl, (fat_part_ptr)
        ld      bc, #PART_TYPE
        add     hl, bc
        ld      a, (hl)                 ; тип раздела
        or      a
        jr      z, fat_part_next        ; пустая запись

        ;; Начальный сектор раздела лежит по +8, младшим байтом вперёд.
        ld      hl, (fat_part_ptr)
        ld      bc, #PART_LBA
        add     hl, bc
        ex      de, hl
        ld      hl, #fat_part_base
        call    m32_copy

        ld      a, (fat_part_base+0)
        ld      hl, #fat_part_base+1
        or      (hl)
        inc     hl
        or      (hl)
        inc     hl
        or      (hl)
        jr      z, fat_part_next        ; раздел с нулевого сектора не бывает

        ld      hl, #fat_part_base
        call    m32_load_dehl
        ld      ix, #_fat_sec_buf
        call    _sd_read_sector
        jr      c, fat_part_next
        call    fat_check_bpb
        jr      nc, fat_mount_parse

fat_part_next:
        ld      hl, (fat_part_ptr)
        ld      bc, #PART_LEN
        add     hl, bc
        ld      (fat_part_ptr), hl
        ld      hl, #fat_part_left
        dec     (hl)
        jr      nz, fat_part_try
        jp      fat_mount_fail

;; -- Разбор BPB --
;;
;; Сюда попадаем, когда в буфере лежит проверенный BPB, а fat_part_base
;; говорит, с какого сектора начинается том.
fat_mount_parse:
        ;; Секторов в кластере - степень двойки (проверил fat_check_bpb):
        ;; умножаем сдвигами, считаем log2.
        ld      a, (_fat_sec_buf + BPB_SPC)
        ld      (_fat_spc), a
        ld      b, #0
fat_spc_log:
        srl     a
        jr      z, fat_spc_done
        inc     b
        jr      fat_spc_log
fat_spc_done:
        ld      a, b
        ld      (_fat_spc_shift), a

        ;; fat_start = начало раздела + reserved
        ld      hl, #_fat_start
        ld      a, (_fat_sec_buf + BPB_RSVD)
        ld      (hl), a
        inc     hl
        ld      a, (_fat_sec_buf + BPB_RSVD + 1)
        ld      (hl), a
        inc     hl
        xor     a
        ld      (hl), a
        inc     hl
        ld      (hl), a

        ;; Смещение раздела прибавляем один раз, здесь: дальше всё
        ;; считается от fat_start.
        ld      hl, #_fat_start
        ld      de, #fat_part_base
        call    m32_add

        ;; data_start = fat_start + num_fats * fat_size32
        ld      hl, #_fat_data_start
        ld      de, #_fat_start
        call    m32_copy

        ld      a, (_fat_sec_buf + BPB_NFATS)  ; копий FAT, не ноль (fat_check_bpb)
        ld      c, a
fat_add_fat:
        ld      hl, #_fat_data_start
        ld      de, #_fat_sec_buf + BPB_FATSZ32  ; FATsz32 лежит младшим байтом вперёд
        call    m32_add
        dec     c
        jr      nz, fat_add_fat

        ;; Корневой кластер.
        ld      hl, #_fat_root_clus
        ld      de, #_fat_sec_buf + BPB_ROOT
        call    m32_copy

        or      a                       ; CY=0
        ret

fat_mount_fail:
        scf
        ret

;; Похоже ли содержимое буфера на BPB тома FAT32? CY=0 - да.
;;
;; Проверяем четыре поля сразу: у таблицы разделов на этом месте начало
;; загрузочного кода, одно совпадение там набраться может, четыре - нет.
fat_check_bpb:
        call    fat_check_sig
        ret     c

        ld      a, (_fat_sec_buf + BPB_BPS)          ; байт на сектор = 512
        or      a
        jr      nz, fat_bpb_no
        ld      a, (_fat_sec_buf + BPB_BPS + 1)
        cp      #0x02
        jr      nz, fat_bpb_no

        ld      a, (_fat_sec_buf + BPB_SPC)          ; секторов в кластере
        or      a
        jr      z, fat_bpb_no
        ld      b, a
        dec     a
        and     b
        jr      nz, fat_bpb_no                  ; обязана быть степень двойки

        ld      a, (_fat_sec_buf + BPB_NFATS)          ; копий FAT
        or      a
        jr      z, fat_bpb_no

        ;; FATsz16 ноль: у FAT12/16 он не ноль, а на месте FATsz32 у них
        ;; номер диска и подпись 0x29.
        ld      a, (_fat_sec_buf + BPB_FATSZ16)
        ld      hl, #_fat_sec_buf + BPB_FATSZ16 + 1
        or      (hl)
        jr      nz, fat_bpb_no

        ;; FATsz32 не ноль.
        ld      a, (_fat_sec_buf + BPB_FATSZ32)
        ld      hl, #_fat_sec_buf + BPB_FATSZ32 + 1
        or      (hl)
        inc     hl
        or      (hl)
        inc     hl
        or      (hl)
        jr      z, fat_bpb_no

        or      a                               ; CY=0
        ret
fat_bpb_no:
        scf
        ret

;; Подпись 0x55AA в конце сектора в буфере? CY=0 - есть.
fat_check_sig:
        ld      a, (_fat_sec_buf + MBR_SIG)
        cp      #0x55
        jr      nz, fat_bpb_no
        ld      a, (_fat_sec_buf + MBR_SIG + 1)
        cp      #0xAA
        jr      nz, fat_bpb_no
        ret                     ; CY=0 от cp

;; -- Кластер -> первый его сектор --
;;
;; lba = data_start + (clus - 2) * spc
;;
;; Вход: _fat_clus. Выход: _fat_lba.
_fat_clus_to_lba::
        ld      a, (_fat_spc_shift)
        ld      bc, #_fat_data_start
        ;; переходим к fat_clus_to_lba_with ниже

;; То же с параметрами тома в регистрах: A - log2 секторов в кластере, BC -
;; где лежит номер первого сектора данных. Открытый файл помнит свои:
;; его том может быть не тем, чей каталог открыт.
fat_clus_to_lba_with::
        push    bc
        push    af
        ld      hl, #_fat_lba
        ld      de, #_fat_clus
        call    m32_copy
        ld      hl, #_fat_lba
        ld      a, #2           ; номер кластера отсчитывается от двух
        call    m32_sub_a
        pop     af
        ld      hl, #_fat_lba
        call    m32_shl_n
        pop     de
        jp      m32_add

;; -- Следующий кластер цепочки --
;;
;; Вход: _fat_clus. Выход: _fat_clus = следующий, CY=0.
;; CY=1 - цепочка кончилась или карта не ответила (что именно, говорит
;; fat_io_err).
_fat_next_clus::
        call    fat_entry_ptr
        jr      c, fnc_io_err
        ld      de, #_fat_clus
        ;; переходим к fat_take_entry ниже

;; Запись FAT из (HL) в (DE). Старшие четыре бита в FAT32 зарезервированы
;; и гасятся, иначе сравнение с меткой конца не сойдётся.
;; CY=1 - конец цепочки: всё, что не меньше 0x0FFFFFF8.
fat_take_entry:
        ld      a, (hl)
        ld      (de), a
        inc     hl
        inc     de
        ld      a, (hl)
        ld      (de), a
        inc     hl
        inc     de
        ld      a, (hl)
        ld      (de), a
        inc     hl
        inc     de
        ld      a, (hl)
        and     #0x0F
        ld      (de), a
        cp      #0x0F
        jr      nz, fte_more
        dec     de
        ld      a, (de)
        cp      #0xFF
        jr      nz, fte_more
        dec     de
        ld      a, (de)
        cp      #0xFF
        jr      nz, fte_more
        dec     de
        ld      a, (de)
        cp      #0xF8
        ccf
        ret
fte_more:
        or      a
        ret

fnc_io_err:
        ld      a, #1
        ld      (fat_io_err), a
        ret                     ; CY=1 от fat_entry_ptr

;; -- Открыть каталог --
;;
;; Вход: _fat_clus - первый кластер каталога. Выход: CY=0.
;; Портит _fat_lba.
_fat_dir_open::
        ld      hl, #fat_dir_clus
        ld      de, #_fat_clus
        call    m32_copy
        xor     a
        ld      (fat_dir_sec), a
        jp      fat_dir_read_sec

;; То же для корня.
_fat_dir_open_root::
        ld      hl, #_fat_clus
        ld      de, #_fat_root_clus
        call    m32_copy
        jp      _fat_dir_open

;; Прочитать текущий сектор каталога в _fat_sec_buf.
fat_dir_read_sec:
        ld      hl, #_fat_clus
        ld      de, #fat_dir_clus
        call    m32_copy
        call    _fat_clus_to_lba

        ;; _fat_lba += fat_dir_sec
        ld      a, (fat_dir_sec)
        ld      e, a
        ld      d, #0
        ld      hl, (_fat_lba)
        add     hl, de
        ld      (_fat_lba), hl
        jr      nc, fdr_lba_done
        ld      hl, (_fat_lba+2)
        inc     hl
        ld      (_fat_lba+2), hl
fdr_lba_done:

        ld      hl, #_fat_lba
        call    m32_load_dehl
        ld      ix, #_fat_sec_buf
        call    _sd_read_sector
        jr      nc, fdr_ok
        ld      a, #1
        ld      (fat_io_err), a
        scf
        ret
fdr_ok:
        ld      hl, #_fat_sec_buf
        ld      (fat_dir_ptr), hl
        ld      a, #512 / DE_LEN   ; записей в секторе
        ld      (fat_dir_left), a
        or      a
        ret

;; Перейти к следующему сектору каталога. CY=1 - секторов больше нет.
fat_dir_advance:
        ld      a, (fat_dir_sec)
        inc     a
        ld      b, a
        ld      a, (_fat_spc)
        cp      b
        jr      z, fda_next_clus
        ld      a, b
        ld      (fat_dir_sec), a
        jp      fat_dir_read_sec
fda_next_clus:
        ld      hl, #_fat_clus
        ld      de, #fat_dir_clus
        call    m32_copy
        call    _fat_next_clus
        ret     c               ; цепочка каталога кончилась
        ld      hl, #fat_dir_clus
        ld      de, #_fat_clus
        call    m32_copy
        xor     a
        ld      (fat_dir_sec), a
        jp      fat_dir_read_sec

;; -- Место обхода каталога --
;;
;; 8 байт: кластер сектора в буфере (4), сектор в кластере, сколько записей
;; в нём осталось, подпись сектора (2). Снимается между записями: имя
;; собирается заново с каждой _fat_dir_next. Сумма ловит каталог, который
;; изменили, пока его место хранилось.

;; Снять место обхода в DE (8 байт). Портит A, BC, DE, HL.
_fat_dir_tell::
        ld      hl, #fat_dir_clus
        ld      bc, #5
        ldir
        ld      a, (fat_dir_left)
        ld      (de), a
        inc     de
        push    de
        call    fat_sec_sum
        pop     de
        ex      de, hl
        ld      (hl), e
        inc     hl
        ld      (hl), d
        ret

;; Встать на место обхода из HL (8 байт): сектор читается заново.
;; Выход: CY=0. CY=1 - A = 1 карта не ответила, 2 сектор уже не тот.
;; Портит всё, кроме IX; _fat_clus, _fat_lba.
_fat_dir_seek::
        ld      de, #fat_dir_clus
        ld      bc, #5
        ldir
        ld      a, (hl)
        inc     hl
        ld      e, (hl)
        inc     hl
        ld      d, (hl)
        push    de              ; сумма
        push    af              ; записей осталось
        push    ix
        call    fat_dir_read_sec
        pop     ix
        pop     bc
        pop     de
        ld      a, #1
        ret     c
        ld      a, b
        ld      (fat_dir_left), a
        ;; fat_dir_ptr = буфер + (записей в секторе - осталось) * 32
        ld      a, #512 / DE_LEN
        sub     b
        ld      l, a
        ld      h, #0
        add     hl, hl
        add     hl, hl
        add     hl, hl
        add     hl, hl
        add     hl, hl
        push    de
        ld      de, #_fat_sec_buf
        add     hl, de
        ld      (fat_dir_ptr), hl
        call    fat_sec_sum
        pop     de
        or      a
        sbc     hl, de
        ld      a, #2
        scf
        ret     nz
        xor     a
        ret

;; HL = подпись _fat_sec_buf: по байту на половину сектора, сложение с
;; поворотом - перестановка байт её меняет. Портит A, BC, DE.
fat_sec_sum:
        ld      hl, #_fat_sec_buf
        call    fss_half
        ld      e, a
        call    fss_half
        ld      d, a
        ex      de, hl
        ret
fss_half:
        xor     a
        ld      b, a            ; 256 байт
fss_loop:
        add     a, (hl)
        rlca
        inc     hl
        djnz    fss_loop
        ret

;; -- Следующая запись каталога --
;;
;; Выход: A=1 - запись разобрана в _fat_ent_*, _fat_ent_end стоит на нуле
;;        в конце имени;
;;        A=0 - каталог кончился;
;;        CY=1 - карта не ответила.
;; Портит _fat_clus, _fat_lba.
;;
;; Записи "." и ".." возвращаются как есть: решать, показывать их или нет,
;; должен навигатор, а не библиотека.
;;
;; Запись в _fat_sec_buf на время разбора держит IX; в fat_dir_ptr она
;; кладётся на выходе и перед сменой сектора.
_fat_dir_next::
        push    ix
        xor     a
        ld      (fat_io_err), a
        ld      (fat_lfn_ok), a
        ld      ix, (fat_dir_ptr)

fdn_entry:
        ld      hl, #fat_dir_left
        ld      a, (hl)
        or      a
        jr      z, fdn_sector
        dec     (hl)

        ld      a, (ix + 0)
        or      a
        jr      z, fdn_end      ; нулевой первый байт - дальше каталог пуст
        cp      #DE_DELETED
        jr      z, fdn_skip     ; стёртая запись
        ld      c, a
        ld      a, (ix + DE_ATTR)
        cp      #ATTR_LFN
        jr      z, fdn_lfn
        and     #ATTR_VOLUME
        jp      z, fdn_short

fdn_skip:
        ;; Пропущенная запись (стёртая, метка тома) рвёт набранное длинное
        ;; имя: оно относилось бы к другому файлу.
        xor     a
        ld      (fat_lfn_ok), a
fdn_next:
        ld      bc, #DE_LEN
        add     ix, bc
        jr      fdn_entry

fdn_sector:
        ld      (fat_dir_ptr), ix
        call    fat_dir_advance
        ld      ix, (fat_dir_ptr)
        jr      nc, fdn_entry
        ld      a, (fat_io_err)
        or      a
        jr      z, fdn_end
        pop     ix
        scf
        ret

fdn_end:
        ld      (fat_dir_ptr), ix
        pop     ix
        xor     a
        ret

;; -- Часть длинного имени --
;;
;; На диске такие записи лежат перед короткой и в обратном порядке: первой
;; идёт последняя часть имени, помеченная битом 0x40. Её место даёт номер
;; части, каждая следующая ложится на 13 знаков ниже, и имя собирается
;; одним проходом. Буфер имени отдельно от буфера сектора, поэтому имя на
;; границе секторов цело.
;;
;; Вход: C - первый байт записи. Что вышло, говорят fat_lfn_ok и
;; fat_lfn_seq.
fdn_lfn:
        ld      a, c
        bit     6, a
        jr      z, fl_cont

        ;; Начало нового имени.
        and     #0x3F
        jr      z, fl_bad       ; нулевого номера не бывает
        cp      #LFN_MAX + 1
        jr      nc, fl_bad      ; длиннее предела формата
        ld      (fat_lfn_seq), a

        ;; Ноль в самый конец имени: если длина кратна 13, своего
        ;; терминатора у имени нет.
        call    fat_lfn_slot
        ld      (hl), #0
        ld      (fat_lfn_dst), hl
        ld      (_fat_ent_end), hl

        ld      a, (ix + LFN_CHKSUM)
        ld      (fat_lfn_sum), a
        ld      a, #1
        ld      (fat_lfn_ok), a
        jr      fl_chars

fl_cont:
        ;; Продолжение: номер обязан идти ровно на единицу вниз, и имя до
        ;; сих пор должно быть целым.
        and     #0x3F
        ld      b, a
        ld      a, (fat_lfn_ok)
        or      a
        jr      z, fdn_next     ; имя уже порвано - ждём начала нового
        ld      a, (fat_lfn_seq)
        cp      b
        jr      nz, fl_bad
        ld      a, (fat_lfn_sum)
        cp      (ix + LFN_CHKSUM)
        jr      nz, fl_bad

fl_chars:
        ;; Знаки этой части - на 13 ниже прошлой.
        ld      hl, (fat_lfn_dst)
        ld      de, #-13
        add     hl, de
        ld      (fat_lfn_dst), hl
        ex      de, hl
        push    ix
        pop     hl
        call    fat_lfn_chars
        jr      nc, fl_chars_ok
        jr      nz, fl_bad      ; знак не переводится; Z - имя кончилось
fl_chars_ok:
        ld      hl, #fat_lfn_seq
        dec     (hl)
        jr      fdn_next

fl_bad:
        xor     a
        ld      (fat_lfn_ok), a
        jp      fdn_next

;; A = номер части. Выход: HL = _fat_ent_name + A*13.
fat_lfn_slot:
        ld      l, a
        ld      h, #0
        ld      d, h
        ld      e, l
        add     hl, hl          ; 2a
        add     hl, hl          ; 4a
        add     hl, de          ; 5a
        add     hl, hl          ; 10a
        add     hl, de          ; 11a
        add     hl, de          ; 12a
        add     hl, de          ; 13a
        ld      de, #_fat_ent_name
        add     hl, de
        ret

;; Знак UTF-16 из (HL) в (DE). ASCII (младший байт 1..0x7F, старший ноль) -
;; на месте: младший байт кладётся сразу. Всё прочее - в flr_slow.
        .macro  LFNCH
        ld      a, (hl)
        ld      (de), a
        inc     hl
        ld      c, a
        dec     a
        or      c               ; разряд 7 - у нуля и у 0x80..0xFF
        and     #0x80
        or      (hl)
        call    nz, flr_slow
        inc     hl
        inc     de
        .endm

;; Разложить 13 символов записи: HL -> запись, DE -> куда класть.
;; CY=0 - все разложены. CY=1 - дальше разбирать нечего: Z=1 - имя
;; кончилось, _fat_ent_end стоит на его нуле; Z=0 - знак не переводится.
;;
;; ASCII как есть, А-я, Ё, ё - в CP866, прочее - отказ и имя 8.3.
fat_lfn_chars:
        inc     hl              ; знаки 1-5 - с байта 1
        .rept   5
        LFNCH
        .endm
        inc     hl
        inc     hl
        inc     hl              ; знаки 6-11 - с байта 14
        .rept   6
        LFNCH
        .endm
        inc     hl
        inc     hl              ; знаки 12-13 - с байта 28
        LFNCH
        LFNCH
        or      a               ; CY=0
        ret

;; Знак не ASCII: C - младший байт, (HL) - старший, DE - куда класть.
;; Возврат - только с переведённым знаком в (DE). Иначе - выход сразу из
;; fat_lfn_chars с её CY=1.
flr_slow:
        ld      a, (hl)
        or      a
        jr      z, flr_zero
        cp      #0x04
        jr      nz, flr_bad
        ld      a, c
        cp      #0x01
        jr      z, flr_yo_hi    ; U+0401 Ё
        cp      #0x10
        jr      c, flr_bad
        cp      #0x40
        jr      c, flr_a_p      ; U+0410..043F -> 0x80..0xAF
        cp      #0x50
        jr      c, flr_r_ya     ; U+0440..044F -> 0xE0..0xEF
        cp      #0x51
        jr      z, flr_yo_lo    ; U+0451 ё
flr_bad:
        pop     af              ; возврат в цепочку знаков - долой
        or      #0xFF           ; Z=0
        scf
        ret
flr_zero:
        ;; Старший байт ноль: годится только 0x0000 - конец имени. Его ноль
        ;; уже в (DE).
        or      c
        jr      nz, flr_bad
        pop     hl
        ld      (_fat_ent_end), de
        scf                     ; Z=1
        ret
flr_a_p:
        add     a, #0x70
        jr      flr_put
flr_r_ya:
        add     a, #0xA0
        jr      flr_put
flr_yo_hi:
        ld      a, #0xF0
        jr      flr_put
flr_yo_lo:
        ld      a, #0xF1
flr_put:
        ld      (de), a
        ret

;; -- Короткая запись: она и закрывает имя --
fdn_short:
        ;; Длинное имя годится, только если оно собралось целиком (дошли до
        ;; первой части) и его контрольная сумма сходится с именем 8.3.
        ;; Сумма - единственное, что связывает записи длинного имени с
        ;; короткой.
        ld      a, (fat_lfn_ok)
        or      a
        jr      z, fs_short_name
        ld      a, (fat_lfn_seq)
        or      a
        jr      nz, fs_short_name
        push    ix
        pop     hl
        call    fat_short_sum
        ld      hl, #fat_lfn_sum
        cp      (hl)
        jr      z, fs_fields    ; имя уже лежит в _fat_ent_name

fs_short_name:
        call    fat_short_name

fs_fields:
        ld      a, (ix + DE_ATTR)
        ld      (_fat_ent_attr), a

        ;; Номер кластера собран из двух половин, лежащих врозь: младшая на
        ;; +26, старшая на +20.
        ld      l, (ix + DE_CLUS_LO)
        ld      h, (ix + DE_CLUS_LO + 1)
        ld      (_fat_ent_clus), hl
        ld      l, (ix + DE_CLUS_HI)
        ld      h, (ix + DE_CLUS_HI + 1)
        ld      (_fat_ent_clus + 2), hl

        ld      l, (ix + DE_SIZE)
        ld      h, (ix + DE_SIZE + 1)
        ld      (_fat_ent_size), hl
        ld      l, (ix + DE_SIZE + 2)
        ld      h, (ix + DE_SIZE + 3)
        ld      (_fat_ent_size + 2), hl

        ld      bc, #DE_LEN
        add     ix, bc
        ld      (fat_dir_ptr), ix
        pop     ix
        ld      a, #1
        or      a               ; CY=0
        ret

;; Контрольная сумма имени 8.3 - та же, что записана в частях длинного
;; имени. Вход: HL -> запись. Выход: A.
fat_short_sum:
        xor     a
        ld      b, #11
fss_l:
        rrca
        add     a, (hl)
        inc     hl
        djnz    fss_l
        ret

;; Имя 8.3 -> строка в _fat_ent_name: хвостовые пробелы долой, точка
;; только если расширение непустое. Вход: IX -> запись.
fat_short_name:
        push    ix
        pop     hl
        ld      de, #_fat_ent_name
        ld      b, #8
        call    fsn_copy
        push    ix
        pop     hl
        ld      bc, #8
        add     hl, bc
        ld      a, (hl)
        cp      #'        ; пробел
        jr      z, fsn_done     ; расширения нет - и точки не надо
        ld      a, #'.
        ld      (de), a
        inc     de
        ld      b, #3
        call    fsn_copy
fsn_done:
        xor     a
        ld      (de), a
        ld      (_fat_ent_end), de
        ret

;; B символов из (HL) в (DE), хвостовые пробелы отбрасываются.
;;
;; Копируем всё подряд, а потом отматываем: считать "сколько было не
;; пробелов" нельзя - пробел может стоять и в середине.
fsn_copy:
        push    de
        ld      c, b
fsn_l:
        ld      a, (hl)
        inc     hl
        call    _fat_lower
        ld      (de), a
        inc     de
        djnz    fsn_l
        ld      b, c
fsn_trim:
        dec     de
        ld      a, (de)
        cp      #'        ; пробел
        jr      nz, fsn_keep
        djnz    fsn_trim
        pop     de              ; одни пробелы - вернуться в начало
        ret
fsn_keep:
        inc     de
        pop     hl              ; начало больше не нужно
        ret

;; -- Цепочка кластеров -> отрезки --
;;
;; Отрезок - "первый кластер плюс сколько подряд", 6 байт вместо четырёх
;; на каждый кластер. Нефрагментированный файл - одна запись.
;;
;; Раскладка в странице (окно 0xC000):
;;   +0   слово: сколько отрезков
;;   +2   отрезки по 6 байт: кластер (4), сколько подряд (2)
;;
;; Соседние кластеры лежат в секторе FAT соседними четвёрками байт: внутри
;; отрезка указатель едет на 4 байта вперёд, адрес сектора пересчитывается
;; только на его границе, раз на 128 кластеров.
;;
;; Вход:  _fat_clus = первый кластер файла, A = номер страницы.
;; Выход: CY=0, _fat_ext_count = сколько получилось отрезков.
;;        CY=1 - карта не ответила либо отрезков больше, чем влезает
;;        (что именно, говорит _fat_ext_overflow).
_fat_build_extents::
        call    fat_page_enter
        xor     a
        ld      (_fat_ext_overflow), a
        ld      hl, #0
        ld      (_fat_ext_count), hl

        ld      hl, #EXT_FIRST
        ld      (fat_ext_ptr), hl

        ;; Пустой файл: кластера нет, отрезков ноль.
        ld      a, (_fat_clus+3)
        or      a
        jr      nz, fbe_have
        ld      a, (_fat_clus+2)
        or      a
        jr      nz, fbe_have
        ld      a, (_fat_clus+1)
        or      a
        jr      nz, fbe_have
        ld      a, (_fat_clus)
        cp      #2
        jp      c, fbe_done

fbe_have:
        ;; Начать отрезок с _fat_clus.
        ld      hl, #fat_ext_first
        ld      de, #_fat_clus
        call    m32_copy
        ld      hl, #1
        ld      (fat_ext_run), hl
        call    fbe_set_expect

fbe_sector:
        ;; Пересчитать адрес записи в FAT для текущего кластера. Сюда
        ;; попадаем только на разрыве отрезка или на границе сектора.
        call    fat_entry_ptr
        jp      c, fbe_io_err

        ;; Забрать в регистры то, с чем работает горячий цикл.
        ld      de, (fat_ext_expect)
        ld      bc, (fat_ext_expect+2)
        ld      ix, (fat_ext_run)

;; -- Горячий цикл --
;;
;; Здесь тратится почти всё время открытия файла, поэтому всё, что нужно
;; циклу, лежит в регистрах: HL - место в секторе FAT, BC:DE (B старший
;; байт, E младший) - номер кластера, при котором отрезок продолжается,
;; IX - сколько кластеров в отрезке уже набралось.
;;
;; Сравнение побайтовое, с выходом на первом несовпавшем: разбор причины
;; (конец цепочки или разрыв) стоит дорого, но случается раз на отрезок.
fbe_inner:
        ld      a, (hl)
        inc     hl
        cp      e
        jr      nz, fbe_mis1
        ld      a, (hl)
        inc     hl
        cp      d
        jr      nz, fbe_mis2
        ld      a, (hl)
        inc     hl
        cp      c
        jr      nz, fbe_mis3
        ld      a, (hl)
        inc     hl
        and     #0x0F           ; старшие четыре бита зарезервированы
        cp      b
        jr      nz, fbe_mis4

        ;; Отрезок продолжается. Адрес следующей записи пересчитывать не
        ;; надо: она лежит прямо за этой.
        inc     ix
        inc     de
        ld      a, d
        or      e
        jr      nz, fbe_no_carry
        inc     bc
fbe_no_carry:
        ld      a, l
        cp      #<(fat_tab_buf + 512)
        jr      nz, fbe_inner
        ld      a, h
        cp      #>(fat_tab_buf + 512)
        jr      nz, fbe_inner

        ;; Сектор кончился - сложить регистры обратно и взять следующий.
        call    fbe_store_regs_set_clus
        jp      fbe_sector

;; Несовпадение. Отматываем HL на начало записи - каждая точка входа
;; знает, сколько байт успела съесть.
fbe_mis4:
        dec     hl
fbe_mis3:
        dec     hl
fbe_mis2:
        dec     hl
fbe_mis1:
        dec     hl
        ld      (fat_ext_run), ix

        ;; Прочитать запись целиком: в горячем цикле мы бросили сравнение
        ;; на первом несовпавшем байте и всех четырёх не видели. Куда увела
        ;; цепочка, кладётся сразу в _fat_clus: с него начнётся следующий
        ;; отрезок.
        ld      de, #_fat_clus
        call    fat_take_entry
        jr      c, fbe_last
        call    fbe_close
        jr      nc, fbe_have
        jr      fbe_overflow
fbe_last:
        call    fbe_close
        jr      c, fbe_overflow
        jr      fbe_done

;; Сложить регистры горячего цикла обратно в память. HL не трогаем: он
;; ещё нужен вызывающему.
;;
;; Текущий кластер - это тот, которого мы ждали, минус один: пока отрезок
;; шёл, "ждём такой-то" уезжало на кластер вперёд вместе с указателем.
fbe_store_regs_set_clus:
        ld      (fat_ext_expect), de
        ld      (fat_ext_expect+2), bc
        ld      (fat_ext_run), ix
        push    hl
        ld      hl, #_fat_clus
        ld      de, #fat_ext_expect
        call    m32_copy
        ld      hl, #_fat_clus
        ld      a, #1
        call    m32_sub_a
        pop     hl
        ret

fbe_done:
        call    fbe_finish
        or      a
        ret

fbe_overflow:
        ld      a, #1
        ld      (_fat_ext_overflow), a
fbe_io_err:
        call    fbe_finish
        scf
        ret

;; Записать в заголовок страницы, сколько отрезков вышло, и вернуть
;; прежнюю страницу.
fbe_finish:
        ld      hl, (_fat_ext_count)
        ld      (EXT_COUNT), hl
        jp      fat_page_leave

;; Закрыть текущий отрезок: дописать его в страницу. CY=1 - не влезло.
fbe_close:
        ld      hl, (_fat_ext_count)
        ld      de, #FAT_EXT_MAX
        or      a
        sbc     hl, de
        jr      c, fbe_close_ok
        scf                     ; отрезков больше, чем держит страница
        ret
fbe_close_ok:
        ld      hl, (fat_ext_ptr)
        ld      de, #fat_ext_first
        call    m32_copy
        ld      de, (fat_ext_run)
        ld      (hl), e
        inc     hl
        ld      (hl), d
        inc     hl
        ld      (fat_ext_ptr), hl
        ld      hl, (_fat_ext_count)
        inc     hl
        ld      (_fat_ext_count), hl
        or      a
        ret

;; fat_ext_expect = _fat_clus + 1 - номер кластера, при котором отрезок
;; продолжается.
fbe_set_expect:
        ld      hl, #fat_ext_expect
        ld      de, #_fat_clus
        call    m32_copy
        ld      hl, #fat_ext_expect
        ;; переходим к m32_inc ниже

;; (HL) += 1 для 32-битного числа.
m32_inc:
        inc     (hl)
        ret     nz
        inc     hl
        inc     (hl)
        ret     nz
        inc     hl
        inc     (hl)
        ret     nz
        inc     hl
        inc     (hl)
        ret

;; Прочитать сектор FAT, где лежит запись для _fat_clus, и вернуть в HL
;; адрес самой записи. CY=1 - карта не ответила.
;;
;; Общая у _fat_next_clus и построения отрезков. Сектор кэшируется: в нём
;; 128 записей, на сплошном файле сюда заходят раз на 128 кластеров.
fat_entry_ptr:
        ;; Сектор FAT = fat_start + clus/128. Делить семью сдвигами вправо
        ;; дорого, а clus>>7 - это (clus>>8)<<1 плюс седьмой бит младшего
        ;; байта: сдвиг всего один.
        ld      hl, #fat_tmp
        ld      de, #_fat_clus+1
        ld      b, #3
fbe_cp3:
        ld      a, (de)
        ld      (hl), a
        inc     hl
        inc     de
        djnz    fbe_cp3
        xor     a
        ld      (fat_tmp+3), a
        ld      hl, #fat_tmp
        call    m32_shl
        ld      a, (_fat_clus)
        rlca
        jr      nc, fbe_no_bit
        ld      hl, #fat_tmp
        inc     (hl)
fbe_no_bit:
        ld      hl, #fat_tmp
        ld      de, #_fat_start
        call    m32_add

        ld      a, (fat_tab_valid)
        or      a
        jr      z, fbe_read
        ld      hl, #fat_tmp
        ld      de, #fat_tab_lba
        ld      b, #4
fbe_same:
        ld      a, (de)
        cp      (hl)
        jr      nz, fbe_read
        inc     hl
        inc     de
        djnz    fbe_same
        jr      fbe_ptr
fbe_read:
        ld      hl, #fat_tab_lba
        ld      de, #fat_tmp
        call    m32_copy
        xor     a
        ld      (fat_tab_valid), a
        ld      hl, #fat_tmp
        call    m32_load_dehl
        ld      ix, #fat_tab_buf
        call    _sd_read_sector
        ret     c
        ld      a, #1
        ld      (fat_tab_valid), a
fbe_ptr:
        ld      a, (_fat_clus)
        and     #0x7F
        ld      l, a
        ld      h, #0
        add     hl, hl
        add     hl, hl
        ld      de, #fat_tab_buf
        add     hl, de
        or      a
        ret

;; Имена 8.3 на диске заглавные, в CP866: к нижнему регистру, как длинные.
_fat_lower::
        cp      #0x80
        jr      nc, fat_lower_ru
        cp      #'A
        ret     c
        cp      #'Z+1
        ret     nc
        or      #0x20           ; строчная - разряд 5
        ret
fat_lower_ru:
        cp      #0xF0           ; Ё
        jr      nz, fat_lower_r1
        inc     a               ; ё
        ret
fat_lower_r1:
        cp      #0xA0
        ret     nc              ; строчные а-п и всё, что выше, уже строчные
        cp      #0x90
        jr      nc, fat_lower_r2
        or      #0x20           ; А-П -> а-п
        ret
fat_lower_r2:
        add     a, #0x50        ; Р-Я -> р-я
        ret
