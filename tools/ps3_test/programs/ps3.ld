/* SPDX-License-Identifier: GPL-3.0-or-later
   Puts our test programs together the way a PlayStation 3 program lies in memory: code from 0x10000, data from
   0x10000000, and the two extra headers (0x60000001, 0x60000002) that name its priority and the system functions it wants. */
ENTRY(_start)
PHDRS
{
    code PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
    tls PT_TLS FLAGS(4);
    process 0x60000001;
    parameters 0x60000002;
}
SECTIONS
{
    . = 0x10000 + SIZEOF_HEADERS;
    .text : { *(.text .text.*) } :code
    .rodata : { *(.rodata .rodata.* .ps3.names) } :code
    .ps3.ids :
    {
        ids_sysPrxForUser = .; *(.ps3.ids.sysPrxForUser) count_sysPrxForUser = ABSOLUTE((. - ids_sysPrxForUser) / 4);
        ids_sys_fs = .; *(.ps3.ids.sys_fs) count_sys_fs = ABSOLUTE((. - ids_sys_fs) / 4);
        ids_cellAudio = .; *(.ps3.ids.cellAudio) count_cellAudio = ABSOLUTE((. - ids_cellAudio) / 4);
        ids_sys_io = .; *(.ps3.ids.sys_io) count_sys_io = ABSOLUTE((. - ids_sys_io) / 4);
        ids_cellSysutil = .; *(.ps3.ids.cellSysutil) count_cellSysutil = ABSOLUTE((. - ids_cellSysutil) / 4);
        ids_cellSysmodule = .; *(.ps3.ids.cellSysmodule) count_cellSysmodule = ABSOLUTE((. - ids_cellSysmodule) / 4);
        ids_cellGcmSys = .; *(.ps3.ids.cellGcmSys) count_cellGcmSys = ABSOLUTE((. - ids_cellGcmSys) / 4);
        ids_sys_net = .; *(.ps3.ids.sys_net) count_sys_net = ABSOLUTE((. - ids_sys_net) / 4);
        ids_cellGame = .; *(.ps3.ids.cellGame) count_cellGame = ABSOLUTE((. - ids_cellGame) / 4);
        ids_cellGameExec = .; *(.ps3.ids.cellGameExec) count_cellGameExec = ABSOLUTE((. - ids_cellGameExec) / 4);
        ids_cellPngDec = .; *(.ps3.ids.cellPngDec) count_cellPngDec = ABSOLUTE((. - ids_cellPngDec) / 4);
        ids_cellJpgDec = .; *(.ps3.ids.cellJpgDec) count_cellJpgDec = ABSOLUTE((. - ids_cellJpgDec) / 4);
        ids_cellNetCtl = .; *(.ps3.ids.cellNetCtl) count_cellNetCtl = ABSOLUTE((. - ids_cellNetCtl) / 4);
    } :code
    .ps3.wishes : { ps3_wishes = .; KEEP(*(.ps3.wishes)) ps3_wishes_end = .; } :code
    .ps3.process : { KEEP(*(.ps3.process)) } :code :process
    .ps3.parameters : { KEEP(*(.ps3.parameters)) } :code :parameters
    . = 0x10000000;
    .tdata : { *(.tdata .tdata.*) } :data :tls
    .tbss : { *(.tbss .tbss.*) } :data :tls
    .data : { *(.data .data.*) } :data
    .opd : { *(.opd) } :data
    .got : { *(.got .toc) } :data
    .ps3.slots :
    {
        slots_sysPrxForUser = .; *(.ps3.slots.sysPrxForUser)
        slots_sys_fs = .; *(.ps3.slots.sys_fs)
        slots_cellAudio = .; *(.ps3.slots.cellAudio)
        slots_sys_io = .; *(.ps3.slots.sys_io)
        slots_cellSysutil = .; *(.ps3.slots.cellSysutil)
        slots_cellSysmodule = .; *(.ps3.slots.cellSysmodule)
        slots_cellGcmSys = .; *(.ps3.slots.cellGcmSys)
        slots_sys_net = .; *(.ps3.slots.sys_net)
        slots_cellGame = .; *(.ps3.slots.cellGame)
        slots_cellGameExec = .; *(.ps3.slots.cellGameExec)
        slots_cellPngDec = .; *(.ps3.slots.cellPngDec)
        slots_cellJpgDec = .; *(.ps3.slots.cellJpgDec)
        slots_cellNetCtl = .; *(.ps3.slots.cellNetCtl)
    } :data
    .bss : { *(.bss .bss.* COMMON) } :data
    /DISCARD/ : { *(.eh_frame .comment .note.* .gnu.*) }
}
