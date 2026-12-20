;; file.s - открыть файл и читать из него.
;;
;; Открытый файл один. Его отрезки лежат в странице _fat_page_work,
;; дескриптор - по постоянному адресу. Раздачи памяти нет.
;;
;; Файл помнит свой носитель: устройство карты и параметры тома. Каталог
;; можно открыть на другом устройстве, файл читается со своего.
;;
;; Позиция переводится в номер сектора через отрезки, результат
;; кэшируется: пока чтение идёт вперёд по одному отрезку, пересчёт
;; сводится к сложению.
;;
;; Счётчики в памяти: чтение сектора портит A, BC, DE, HL и сдвигает IX.

        .module file
        .globl  _fat_open
        .globl  _fat_seek
        .globl  _fat_read_sectors
        .globl  _fat_read_sectors_to_port
        .globl  _fat_read_bytes
        .globl  _fat_file_size
        .globl  _fat_file_pos
        .globl  _fat_file_ext_count

        .globl  _fat_ent_clus
        .globl  _fat_ent_size
        .globl  _fat_build_extents
        .globl  _fat_ext_count
        .globl  _fat_clus
        .globl  _fat_lba
        .globl  _fat_clus_to_lba
        .globl  _fat_spc_shift
        .globl  _fat_data_start
        .globl  fat_clus_to_lba_with
        .globl  _sd_use
        .globl  _sd_dev
        .globl  _fat_sec_buf
        .globl  _fat_page_work
        .globl  fat_page_enter
        .globl  fat_page_leave
        .globl  _sd_read_sector
        .globl  _sd_read_sector_to_port
        .globl  _sd_read_multi_to_port
        .globl  _sd_multi_count
        .globl  m32_copy
        .globl  m32_zero
        .globl  m32_add
        .globl  m32_load_dehl
        .globl  m32_shl_n
        .globl  m32_sub
        .globl  m32_shr

        .include "fw_ports.inc"

        .area   _DATA

;; Дескриптор файла. Размер, позиция и число отрезков видны снаружи как
;; есть.
_fat_file_size::      .ds  4
_fat_file_pos::       .ds  4    ; позиция в байтах
_fat_file_ext_count:: .ds  2    ; сколько отрезков
fh_eidx:              .ds  2    ; какой отрезок сейчас в кэше
fh_estart:            .ds  4    ; сектор файла, с которого он начинается
fh_esecs:             .ds  4    ; сколько в нём секторов
fh_elba:              .ds  4    ; сектор тома, с которого он начинается
fh_dev:               .ds  1    ; устройство карты (_sd_use)
fh_shift:             .ds  1    ; log2 секторов в кластере тома
fh_data:              .ds  4    ; первый сектор области данных тома

ff_tmp:         .ds     4
loc_sec:         .ds     4       ; номер сектора внутри файла
loc_off:         .ds     2       ; смещение внутри сектора
ff_left:        .ds     2       ; сколько ещё осталось прочитать
ff_chunk:       .ds     2       ; сколько берём на этом витке
ff_dst:         .ds     2       ; куда класть в точном режиме
loc_in_ext:      .ds     4       ; секторов до конца текущего отрезка
ff_batch:       .ds     1       ; сколько взяли одной командой

        .area   _CODE

;; -- Открытие --
;;
;; Вход:  _fat_ent_clus и _fat_ent_size заполнены записью каталога.
;; Выход: CY=0. CY=1 - карта не ответила либо файл раздроблен сильнее,
;;        чем держит страница (что именно, скажет _fat_ext_overflow).
;; Портит _fat_clus, _fat_lba.
_fat_open::
        ld      hl, #_fat_clus
        ld      de, #_fat_ent_clus
        call    m32_copy
        ld      a, (_fat_page_work)
        call    _fat_build_extents
        ret     c

        ld      a, (_sd_dev)
        ld      (fh_dev), a
        ld      a, (_fat_spc_shift)
        ld      (fh_shift), a
        ld      hl, #fh_data
        ld      de, #_fat_data_start
        call    m32_copy

        ld      hl, #_fat_file_size
        ld      de, #_fat_ent_size
        call    m32_copy
        ld      hl, #_fat_file_pos
        call    m32_zero
        ld      de, (_fat_ext_count)
        ld      (_fat_file_ext_count), de

        ;; Пустой файл: отрезков нет, кэшировать нечего.
        ld      a, d
        or      e
        ret     z               ; CY=0 от or
        ;; переходим к fat_ext_zero ниже

;; Встать на отрезок 0: он начинается с сектора 0 файла.
fat_ext_zero:
        ld      hl, #fh_estart
        call    m32_zero
        ld      hl, #0
        ;; переходим к fat_cache_ext ниже

;; -- Кэш отрезка --
;;
;; Вход: HL = номер отрезка; fh_estart уже выставлен вызывающим.
;; Кладёт в дескриптор первый сектор тома этого отрезка и его длину.
;; Выход: CY=0.
fat_cache_ext:
        ld      (fh_eidx), hl

        ;; Достать запись из страницы: заголовок 2 байта, дальше по 6.
        ld      a, (_fat_page_work)
        call    fat_page_enter
        ld      d, h
        ld      e, l
        add     hl, hl          ; x2
        add     hl, de          ; x3
        add     hl, hl          ; x6 = EXT_LEN
        ld      de, #EXT_FIRST
        add     hl, de

        ex      de, hl          ; первый кластер отрезка
        ld      hl, #_fat_clus
        call    m32_copy
        ex      de, hl
        ld      e, (hl)
        inc     hl
        ld      d, (hl)         ; сколько кластеров подряд
        push    de

        call    fat_page_leave

        ;; Сектор тома, с которого начинается отрезок.
        ld      a, (fh_shift)
        ld      bc, #fh_data
        call    fat_clus_to_lba_with
        ld      hl, #fh_elba
        ld      de, #_fat_lba
        call    m32_copy

        ;; Секторов в отрезке = кластеров * секторов в кластере.
        pop     de
        ld      hl, #fh_esecs
        ld      (hl), e
        inc     hl
        ld      (hl), d
        inc     hl
        ld      (hl), #0
        inc     hl
        ld      (hl), #0
        ld      a, (fh_shift)
        ld      hl, #fh_esecs
        call    m32_shl_n
        or      a
        ret

;; -- Позиционирование --

;; Установить позицию. Вход: DEHL = смещение в байтах (DE старшее слово).
_fat_seek::
        ld      (_fat_file_pos), hl
        ld      (_fat_file_pos+2), de
        ret

;; Разложить позицию на номер сектора и смещение в нём, подвести кэш
;; отрезка под этот сектор и посчитать _fat_lba.
;;
;; Выход: loc_sec - номер сектора внутри файла, loc_off - смещение в нём,
;; loc_in_ext - секторов до конца отрезка. CY=1 - позиция за последним
;; отрезком.
fat_locate:
        ld      hl, #loc_sec
        ld      de, #_fat_file_pos
        call    m32_copy

        ;; Смещение в секторе - младшие девять бит.
        ld      a, (loc_sec)
        ld      (loc_off), a
        ld      a, (loc_sec+1)
        and     #1
        ld      (loc_off+1), a

        ;; Номер сектора - позиция >> 9 = (позиция >> 8) >> 1: сдвиг на 8 -
        ;; перестановка байт.
        ld      a, (loc_sec+1)
        ld      (loc_sec+0), a
        ld      a, (loc_sec+2)
        ld      (loc_sec+1), a
        ld      a, (loc_sec+3)
        ld      (loc_sec+2), a
        xor     a
        ld      (loc_sec+3), a
        ld      hl, #loc_sec
        call    m32_shr

loc_again:
        ;; ff_tmp = loc_sec - fh_estart; заём - сектор левее отрезка в кэше.
        ld      hl, #ff_tmp
        ld      de, #loc_sec
        call    m32_copy
        ld      hl, #ff_tmp
        ld      de, #fh_estart
        call    m32_sub
        jr      c, loc_rewind

        ;; loc_in_ext = fh_esecs - ff_tmp - секторов до конца отрезка: дальше
        ;; сектора не подряд, пачка через границу нельзя. Заём или ноль -
        ;; сектор правее отрезка.
        ld      hl, #loc_in_ext
        ld      de, #fh_esecs
        call    m32_copy
        ld      hl, #loc_in_ext
        ld      de, #ff_tmp
        call    m32_sub
        jr      c, loc_forward
        ld      hl, #loc_in_ext
        ld      a, (hl)
        inc     hl
        or      (hl)
        inc     hl
        or      (hl)
        inc     hl
        or      (hl)
        jr      z, loc_forward

        ;; Попали. lba = fh_elba + смещение.
        ld      hl, #_fat_lba
        ld      de, #fh_elba
        call    m32_copy
        ld      hl, #_fat_lba
        ld      de, #ff_tmp
        call    m32_add
        or      a
        ret

loc_rewind:
        ;; Назад - перебор отрезков с нуля.
        call    fat_ext_zero
        jr      loc_again

loc_forward:
        ;; Сектор дальше этого отрезка - шагнуть на следующий.
        ld      hl, (fh_eidx)
        inc     hl
        ld      de, (_fat_file_ext_count)
        push    hl
        or      a
        sbc     hl, de
        pop     hl
        ccf
        ret     c               ; отрезки кончились

        ;; fh_estart += fh_esecs.
        push    hl
        ld      hl, #fh_estart
        ld      de, #fh_esecs
        call    m32_add
        pop     hl
        call    fat_cache_ext
        jr      loc_again

;; -- Быстрый режим: целыми секторами --
;;
;; Вход: BC = сколько секторов. _fat_read_sectors кладёт их в память по
;; IX, _fat_read_sectors_to_port отдаёт прямо в порт платы.
;;
;; Позиция обязана стоять на границе сектора: карта отдаёт сектор целиком.
;; Не на границе - отказ, а не подгонка.
;; Все три входа читают с устройства файла и возвращают прежнее, портят
;; _fat_clus и _fat_lba.
_fat_read_sectors::
        ld      hl, #frs_mem
        jr      ff_on_dev

_fat_read_sectors_to_port::
        ld      hl, #frs_port
        jr      ff_on_dev

;; -- Точный режим: сколько попросили, столько и отдадим --
;;
;; Вход: BC = сколько байт, IX = куда.
;;
;; Каждый сектор читается в _fat_sec_buf, наружу копируется нужный кусок.
_fat_read_bytes::
        ld      hl, #frb_entry
ff_on_dev:
        ld      a, (_sd_dev)
        push    af
        push    hl
        push    bc
        ld      a, (fh_dev)
        call    _sd_use
        pop     bc
        pop     hl
        call    ff_jp_hl
        pop     de              ; AF от push af: D = прежнее устройство
        push    af
        ld      a, d
        call    _sd_use
        pop     af
        ret
ff_jp_hl:
        jp      (hl)

;; В память: по команде CMD17 на сектор, чтения пачкой в память нет.
frs_mem:
        call    frs_start
        ret     c
        ret     z
frs_mem_loop:
        ld      hl, #_fat_lba
        call    m32_load_dehl
        call    _sd_read_sector ; IX сам уезжает на сектор вперёд
        ret     c
        call    frs_advance
        ld      hl, (ff_left)
        dec     hl
        call    frs_tail
        ret     c
        ret     z
        jr      frs_mem_loop

;; В порт: пачкой (CMD18) до конца отрезка; команда на каждый сектор
;; стоила бы около 2 тактов на байт. Один сектор - CMD17.
frs_port:
        call    frs_start
        ret     c
        ret     z
frs_port_loop:
        call    frs_batch_n
        cp      #2
        jr      c, frs_port_one
        ld      (_sd_multi_count), a
        ld      (ff_batch), a

        ld      hl, #_fat_lba
        call    m32_load_dehl
        call    _sd_read_multi_to_port
        ret     c

        ld      a, (ff_batch)
        call    frs_advance_n
        ld      hl, (ff_left)
        ld      a, (ff_batch)
        ld      e, a
        ld      d, #0
        or      a
        sbc     hl, de
        jr      frs_port_tail

frs_port_one:
        ld      hl, #_fat_lba
        call    m32_load_dehl
        call    _sd_read_sector_to_port
        ret     c
        call    frs_advance
        ld      hl, (ff_left)
        dec     hl
frs_port_tail:
        call    frs_tail
        ret     c
        ret     z
        jr      frs_port_loop

;; Начало быстрого режима: запомнить заказ BC, найти сектор позиции.
;; Выход: CY=1 - отказ; иначе Z=1 - читать нечего.
frs_start:
        ld      a, b
        or      c
        ret     z               ; CY=0 от or
        ld      (ff_left), bc
        call    fat_locate
        ret     c
        ld      hl, (loc_off)
        ld      a, h
        or      l
        jr      nz, frs_misaligned
        inc     a               ; Z=0; CY=0 от or
        ret
frs_misaligned:
        scf                     ; позиция не на границе сектора
        ret

;; Остаток заказа HL после чтения. Выход: CY=1 - отказ; иначе Z=1 - всё
;; прочитано, Z=0 - сектор следующего чтения найден.
frs_tail:
        ld      (ff_left), hl
        ld      a, h
        or      l
        ret     z               ; CY=0 от or
        call    fat_locate      ; дальше может быть уже другой отрезок
        ret     c
        or      #1              ; Z=0, CY=0
        ret

;; Сколько секторов взять одной командой: меньшее из заказанного и
;; оставшегося в отрезке, не больше 255 (_sd_multi_count - байт).
frs_batch_n:
        ld      a, (loc_in_ext+3)
        ld      hl, #loc_in_ext+2
        or      (hl)
        jr      nz, frs_bn_many
        ld      a, (loc_in_ext+1)
        or      a
        jr      nz, frs_bn_many
        ld      a, (loc_in_ext)
        jr      frs_bn_have
frs_bn_many:
        ld      a, #255
frs_bn_have:
        ld      c, a
        ld      hl, (ff_left)
        ld      a, h
        or      a
        jr      nz, frs_bn_use_c        ; заказано заведомо больше
        ld      a, l
        cp      c
        ret     c                       ; заказано меньше - им и ограничимся
frs_bn_use_c:
        ld      a, c
        ret

;; Сдвинуть позицию на 512 байт вперёд.
frs_advance:
        ld      a, #1
        ;; переходим к frs_advance_n ниже

;; Сдвинуть позицию на A секторов вперёд, то есть на A*512 байт: к
;; старшим трём байтам позиции прибавить A*2.
frs_advance_n:
        ld      l, a
        ld      h, #0
        add     hl, hl
        ld      de, (_fat_file_pos+1)
        add     hl, de
        ld      (_fat_file_pos+1), hl
        ret     nc
        ld      hl, #_fat_file_pos+3
        inc     (hl)
        ret

;; Точный режим (вход _fat_read_bytes выше).
frb_entry:
        ld      a, b
        or      c
        ret     z
        ld      (ff_left), bc
        push    ix
        pop     hl
        ld      (ff_dst), hl

frb_loop:
        call    fat_locate
        ret     c

        ;; Целый сектор с его начала - сразу в приёмник, мимо буфера и LDIR.
        ld      hl, (loc_off)
        ld      a, h
        or      l
        jr      nz, frb_buffered
        ld      a, (ff_left+1)
        cp      #2
        jr      c, frb_buffered ; осталось меньше 512
        ld      hl, #_fat_lba
        call    m32_load_dehl
        ld      ix, (ff_dst)
        call    _sd_read_sector
        ret     c
        ld      (ff_dst), ix
        ld      hl, #512
        ld      (ff_chunk), hl
        jr      frb_advance

frb_buffered:
        ld      hl, #_fat_lba
        call    m32_load_dehl
        ld      ix, #_fat_sec_buf
        call    _sd_read_sector
        ret     c

        ;; Сколько отдать с этого сектора: до его конца, но не больше, чем
        ;; осталось.
        ld      hl, #512
        ld      de, (loc_off)
        or      a
        sbc     hl, de          ; сколько ещё лежит в секторе
        ld      de, (ff_left)
        push    hl
        or      a
        sbc     hl, de
        pop     hl
        jr      c, frb_take     ; в секторе меньше - берём сколько есть
        ex      de, hl          ; иначе берём весь остаток заказа
frb_take:
        ld      (ff_chunk), hl

        ;; Переложить кусок из буфера.
        ld      hl, #_fat_sec_buf
        ld      de, (loc_off)
        add     hl, de
        ld      de, (ff_dst)
        ld      bc, (ff_chunk)
        ldir
        ld      (ff_dst), de

frb_advance:
        ;; Подвинуть позицию и уменьшить остаток.
        ld      hl, (_fat_file_pos)
        ld      de, (ff_chunk)
        add     hl, de
        ld      (_fat_file_pos), hl
        jr      nc, frb_pos_done
        ld      hl, (_fat_file_pos+2)
        inc     hl
        ld      (_fat_file_pos+2), hl
frb_pos_done:

        ld      hl, (ff_left)
        ld      de, (ff_chunk)
        or      a
        sbc     hl, de
        ld      (ff_left), hl
        ld      a, h
        or      l
        jp      nz, frb_loop

        ld      hl, (ff_dst)
        push    hl
        pop     ix              ; приёмник - там, где остановились
        or      a
        ret

