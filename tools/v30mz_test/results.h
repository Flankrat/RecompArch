// SPDX-License-Identifier: GPL-3.0-or-later
// What V30MZ instructions must leave behind, worked out by hand and not taken from a run: from the 80186's published
// behaviour and, where that leaves something open, from reading MesenCE's Core/WS/WsCpu.cpp (b21adf2): the flags of
// products, quotients and AAA, shifts of kind 6, the clocks. The interpreter and recompiled code are written from
// one text (tools/v30mz/semantics.py), so comparing them can't show a mistake in it; this table can.
//
// Before: all registers 0 but cs=1000 ip=0100 ss=2000 sp=0200 ds=3000 es=4000; no flag set; 16 bytes fetched ahead, so
// that `clocks` are only those of the instruction itself. "name=number" sets or expects a register, "@30012=1234" the
// 16-bit word at a 20-bit address, "f=OSZ" the flags (O D I T S Z A P C). Hexadecimal. What isn't named after must be
// as before, and no other memory may be written. ip is behind the instruction unless named. A repeated instruction
// runs until it is done.
#pragma once

struct Result
{
    const char *text, *bytes, *before, *after;
    int clocks;
};

static const Result results[] = {
    // sums
    {"ADD AX,BX", "03 C3", "ax=7FFF bx=1", "ax=8000 f=OSAP", 1},
    {"ADD AL,BL: low nibbles to exactly 15, no half carry", "02 C3", "ax=8 bx=7", "ax=F f=P", 1},
    {"ADD [BX+SI],AL", "00 00", "bx=10 si=2 ax=F0 @30012=1220", "@30012=1210 f=C", 4},
    {"ADC AX,k", "15 FF FF", "f=C", "f=ZAPC", 1},
    {"SBB AL,BL", "1A C3", "bx=FF f=C", "f=ZAPC", 1},
    {"SUB AL,k", "2C 01", "ax=1280", "ax=127F f=OA", 1},
    {"CMP AX,k", "3D 00 80", "ax=7FFF", "f=OSPC", 1},
    {"ADD BX,-1", "83 C3 FF", "bx=1", "bx=0 f=ZAPC", 1},
    {"AND AX,k", "25 F0 0F", "ax=FF0F f=OAC", "ax=0F00 f=P", 1},
    {"OR AX,BX", "0B C3", "ax=8000 bx=1", "ax=8001 f=S", 1},
    {"XOR AX,AX", "33 C0", "ax=1234 f=C", "ax=0 f=ZP", 1},
    {"INC AX keeps the carry", "40", "ax=FFFF f=C", "ax=0 f=ZAPC", 1},
    {"DEC CX", "49", "cx=8000", "cx=7FFF f=OAP", 1},
    {"NEG AL", "F6 D8", "ax=1201", "ax=12FF f=SAPC", 1},
    {"NOT AX", "F7 D0", "ax=00FF f=C", "ax=FF00 f=C", 1},
    {"TEST AL,k", "F6 C0 80", "ax=80 f=C", "f=S", 1},

    // products, quotients, decimal numbers
    {"MUL BL", "F6 E3", "ax=1210 bx=20", "ax=0200 f=OC", 3},
    {"IMUL BX", "F7 EB", "ax=FFFE bx=3", "ax=FFFA dx=FFFF f=Z", 3},
    {"IMUL CX,AX,-2", "6B C8 FE", "ax=5", "cx=FFF6 f=Z", 3},
    {"DIV BL", "F6 F3", "ax=0107 bx=10", "ax=0710", 15},
    {"DIV BX", "F7 F3", "dx=1 bx=2", "ax=8000 dx=0", 23},
    {"IDIV BL", "F6 FB", "ax=FFF9 bx=2", "ax=FFFD f=S", 17},
    {"IDIV BX", "F7 FB", "dx=FFFF ax=FFF9 bx=2", "ax=FFFD dx=FFFF", 24},
    {"IDIV BX: -32768 is no result", "F7 FB", "dx=FFFF bx=2 @00000=2222 @00002=5555",
     "cs=5555 ip=2222 sp=01FA @201FE=F002 @201FC=1000 @201FA=0102", 59},
    {"DIV BX by zero", "F7 F3", "@00000=2222 @00002=5555", "cs=5555 ip=2222 sp=01FA @201FE=F042 @201FC=1000 @201FA=0102 f=Z", 47},
    {"DAA", "27", "ax=9A", "ax=0 f=ZAPC", 10},
    {"DAS", "2F", "f=A", "ax=FA f=SAP", 11},
    {"AAA", "37", "ax=000B", "ax=0101 f=ZAPC", 9},
    {"AAM", "D4 0A", "ax=0063", "ax=0909 f=P", 16},
    {"AAD", "D5 0A", "ax=0307", "ax=0025 f=A", 6},
    {"SALC", "D6", "f=C", "ax=00FF f=C", 8},
    {"CBW", "98", "ax=0080", "ax=FF80", 1},
    {"CWD", "99", "ax=8000", "dx=FFFF", 1},

    // shifts: the distance counts modulo 32
    {"ROL AL,1", "D0 C0", "ax=80", "ax=01 f=OC", 1},
    {"ROR AX,1", "D1 C8", "ax=1", "ax=8000 f=OC", 1},
    {"RCL AX,1", "D1 D0", "ax=8000 f=C", "ax=1 f=OC", 1},
    {"RCR AX,1", "D1 D8", "ax=2 f=C", "ax=8001 f=O", 1},
    {"RCR AL,3", "C0 D8 03", "ax=05 f=C", "ax=60 f=OC", 3},
    {"RCR AL,9: all the way round", "D2 D8", "cx=9 ax=5A f=C", "f=OC", 3},
    {"SHL AX,4", "C1 E0 04", "ax=1801", "ax=8010 f=SC", 3},
    {"SHR AX,1", "D1 E8", "ax=8001", "ax=4000 f=OPC", 1},
    {"SAR AL,33", "C0 F8 21", "ax=81", "ax=C0 f=SPC", 3},
    {"shift of kind 6", "C0 F0 05", "ax=1234 f=C", "ax=1200 f=C", 3},

    // moving things
    {"MOV BL,AH", "8A DC", "ax=1234", "bx=12", 1},
    {"MOV [BP-2],AX is in SS", "89 46 FE", "bp=40 ax=BEEF", "@2003E=BEEF", 1},
    {"MOV AX,ES:[k]", "26 A1 34 12", "@41234=CAFE", "ax=CAFE", 1},
    {"MOV BX,CS:[SI], 8 bits wide there", "2E 8B 1C", "si=200 @10200=0102", "bx=0102", 2},
    {"MOV [DI+k],k", "C7 85 34 12 05 00", "di=2", "@31236=0005", 1},
    {"MOV AX,[k] at an odd address", "A1 01 00", "@30000=1200 @30002=0034", "ax=3412", 2},
    {"MOV AX,[FFFF] ends at 0", "A1 FF FF", "@3FFFE=AB00 @30000=00CD", "ax=CDAB", 2},
    {"MOV [FFFF],AX ends at 0", "A3 FF FF", "ax=1234", "@3FFFE=3400 @30000=0012", 2},
    {"LEA DI,[BX+DI-1]", "8D B9 FF FF", "bx=10 di=5", "di=14", 2},
    {"LDS SI,[BX]", "C5 37", "bx=20 @30020=1111 @30022=2222", "si=1111 ds=2222", 6},
    {"MOV DS,AX", "8E D8", "ax=9", "ds=9", 2},
    {"XCHG AX,DX", "92", "ax=1 dx=2", "ax=2 dx=1", 3},
    {"XCHG [BX],CL", "86 0F", "bx=30 cx=1234 @30030=5678", "cx=1278 @30030=5634", 5},
    {"XLAT", "D7", "bx=40 ax=0102 @30042=AABB", "ax=01BB", 5},
    {"XLAT counts AL without a sign", "D7", "bx=40 ax=0190 @300D0=AABB", "ax=01BB", 5},
    {"PUSH SP", "54", "", "sp=01FE @201FE=01FE", 1},
    {"PUSH -2", "6A FE", "", "sp=01FE @201FE=FFFE", 1},
    {"PUSHA", "60", "ax=1 cx=2 dx=3 bx=4 bp=6 si=7 di=8",
     "sp=01F0 @201FE=1 @201FC=2 @201FA=3 @201F8=4 @201F6=200 @201F4=6 @201F2=7 @201F0=8", 9},
    {"POPA", "61", "sp=01F0 @201FE=1 @201FC=2 @201FA=3 @201F8=4 @201F6=5 @201F4=6 @201F2=7 @201F0=8",
     "ax=1 cx=2 dx=3 bx=4 bp=6 si=7 di=8 sp=0200", 9},
    {"ENTER 4,2", "C8 04 00 02", "bp=100 @200FE=7777", "bp=01FE sp=01F6 @201FE=0100 @201FC=7777 @201FA=01FE", 13},
    {"ENTER 2,16", "C8 02 00 10", "bp=100 @200FE=7777 @200E2=8888",
     "bp=01FE sp=01DC @201FE=0100 @201FC=7777 @201FA=0 @201F8=0 @201F6=0 @201F4=0 @201F2=0 @201F0=0 @201EE=0 @201EC=0 @201EA=0 "
     "@201E8=0 @201E6=0 @201E4=0 @201E2=0 @201E0=8888 @201DE=01FE", 69},
    {"ENTER 0,33: the depth counts modulo 32", "C8 00 00 21", "bp=100", "bp=01FE sp=01FC @201FE=0100 @201FC=01FE", 9},
    {"LEAVE", "C9", "bp=01F0 @201F0=ABCD", "sp=01F2 bp=ABCD", 3},
    {"PUSHF", "9C", "f=C", "sp=01FE @201FE=F003", 2},
    {"POPF", "9D", "@20200=8ED5", "sp=0202 f=ODISZAPC", 3},
    {"LAHF", "9F", "f=SC", "ax=8300", 2},
    {"SAHF", "9E", "ax=D500 f=O", "f=OSZAPC", 4},
    {"STI", "FB", "", "f=I", 4},
    {"STD", "FD", "", "f=D", 4},
    {"CMC", "F5", "f=C", "f=", 4},

    // jumps
    {"JZ, yes", "74 10", "f=Z", "ip=0112", 3},
    {"JZ, no", "74 10", "", "", 1},
    {"JL back", "7C F0", "f=S", "ip=00F2", 3},
    {"LOOP", "E2 FE", "cx=2", "cx=1 ip=0100", 4},
    {"LOOP, over", "E2 FE", "cx=1", "cx=0", 1},
    {"LOOPNZ, stopped by zero", "E0 05", "cx=2 f=Z", "cx=1", 2},
    {"JCXZ", "E3 05", "", "ip=0107", 3},
    {"CALL", "E8 10 00", "", "sp=01FE @201FE=0103 ip=0113", 3},
    {"CALL [BX+10]", "FF 57 10", "bx=50 @30060=0777", "sp=01FE @201FE=0103 ip=0777", 4},
    {"CALL far", "9A 78 56 34 12", "", "cs=1234 ip=5678 sp=01FC @201FE=1000 @201FC=0105", 8},
    {"JMP far [SI]", "FF 2C", "si=10 @30010=1 @30012=2", "ip=1 cs=2", 9},
    {"RET", "C3", "@20200=4321", "ip=4321 sp=0202", 5},
    {"RET 4", "C2 04 00", "@20200=4321", "ip=4321 sp=0206", 5},
    {"RET far", "CB", "@20200=1111 @20202=2222", "ip=1111 cs=2222 sp=0204", 7},
    {"IRET", "CF", "@20200=1111 @20202=2222 @20204=F001", "ip=1111 cs=2222 sp=0206 f=C", 9},
    {"INT 21", "CD 21", "f=I @00084=1234 @00086=5678", "ip=1234 cs=5678 sp=01FA @201FE=F202 @201FC=1000 @201FA=0102 f=", 41},
    {"INTO, no", "CE", "", "", 6},
    {"INTO, yes", "CE", "f=O @00010=1234 @00012=5678", "ip=1234 cs=5678 sp=01FA @201FE=F802 @201FC=1000 @201FA=0101 f=O", 44},
    {"BOUND, the upper limit is inside", "62 07", "ax=4 @30000=1 @30002=4", "", 14},
    {"BOUND, the lower one too, with signs", "62 07", "ax=8000 @30000=8000 @30002=4", "", 14},
    {"BOUND, outside", "62 07", "ax=5 @30000=1 @30002=4 @00014=1234 @00016=5678",
     "ip=1234 cs=5678 sp=01FA @201FE=F002 @201FC=1000 @201FA=0102", 52},

    // strings
    {"MOVSW downwards", "A5", "si=10 di=20 f=D @30010=AAAA", "si=0E di=1E @40020=AAAA", 5},
    {"CMPSB", "A6", "@30000=0001 @40000=0002", "si=1 di=1 f=SAPC", 6},
    {"REP STOSW", "F3 AB", "cx=2 ax=1122", "cx=0 di=4 @40000=1122 @40002=1122", 17},
    {"REPNE SCASB finds the second", "F2 AE", "cx=3 ax=5 @40000=0500", "cx=1 di=2 f=ZP", 23},
    {"REP with nothing to do", "F3 A4", "", "", 5},
    {"LODSB from ES", "26 AC", "ax=1200 @40000=0077", "ax=1277 si=1", 3},

    // ports, and what means nothing
    {"IN AL,DX", "EC", "dx=10 ax=1100", "ax=114A", 6},
    {"IN AX,k", "E5 20", "", "ax=7B7A", 7},
    {"IN AX,DX, 8 bits wide there", "ED", "dx=C0", "ax=9B9A", 7},
    {"IN AX,k at an odd port", "E5 21", "", "ax=787B", 8},
    {"no instruction", "0F", "", "", 1},
    {"for a calculator chip", "D8 C0", "", "", 1},
};
