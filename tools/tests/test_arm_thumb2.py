# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/arm/thumb2.py, the Thumb-2 decoder.

SAMPLES has one or more encodings of every operation, with the text LLVM's disassembler gives them:
thumb2.spelling()'s answer, written out by text() below, must read the same. What the
instructions do, and that decode() gives them their right meaning, is tested by test_arm_v7.py. When llvm-mc is on the
machine, LiveTest also compares thousands of random words with it; it is skipped otherwise.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import random
import re
import shutil
import subprocess
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from arm import flow, isa, thumb2   # noqa: E402
from arm.thumb2 import decode, expand_imm, is_wide, spelling   # noqa: E402

REGS = 'r0 r1 r2 r3 r4 r5 r6 r7 r8 r9 r10 r11 r12 sp lr pc'.split()
CONDS = 'eq ne hs lo mi pl vs vc hi ls ge lt gt le al'.split()


LLVM_MC = shutil.which('llvm-mc') or next((p for v in range(30, 13, -1) if (p := shutil.which(f'llvm-mc-{v}'))), None)
if not LLVM_MC and os.environ.get('GITHUB_ACTIONS'):       # (shown on the run's page, not only among thousands of lines)
    print('::notice title=ARM decoder::llvm-mc is not on this runner, so the comparisons with LLVM (test_arm_thumb2.py, test_arm_isa.py) were left out', flush=True)


def shift_text(shift):
    if not shift:
        return ''
    return ', rrx' if shift[0] == 'rrx' else f', {shift[0]} #{shift[1]}'


def names(*regs):
    return ', '.join(REGS[r] for r in regs if r is not None)


def memory_text(i):
    op, m = i.op.lower(), i.mem
    if op in ('ldm', 'stm'):
        regs = ', '.join(REGS[n] for n in range(16) if i.reglist >> n & 1)
        return f'{op}{"" if m.add else "db"} {REGS[i.rn]}{"!" if m.writeback else ""}, {{{regs}}}'
    if op in ('tbb', 'tbh'):
        return f'{op} [{names(i.rn, i.rm)}{", lsl #1" if op == "tbh" else ""}]'
    if m.exclusive:
        regs = names(i.rd, i.rm, i.rt2)
        return f'{op} {regs}, [{REGS[i.rn]}{f", #{i.imm}" if i.imm else ""}]'
    regs = '' if op in ('pld', 'pldw', 'pli') else names(i.rd, i.rt2) + ', '
    if i.rm is not None:
        offset = names(i.rm) + shift_text(i.shift)
    else:
        offset = f'#{"" if m.add else "-"}{i.imm}'
    if not m.index:
        where = f'[{REGS[i.rn]}], {offset}'
    elif i.rm is None and not i.imm and m.add and not m.writeback:
        where = f'[{REGS[i.rn]}]'
    else:
        where = f'[{REGS[i.rn]}, {offset}]{"!" if m.writeback else ""}'
    return f'{op}{"t" if m.user else ""} {regs}{where}'


def text(i):
    """An instruction written the way LLVM writes it (without .w)."""
    op, s = i.op.lower(), 's' if i.sets_flags else ''
    if i.mem:
        return memory_text(i)
    if i.flow:
        cond = CONDS[i.cond] if i.cond != thumb2.ALWAYS else ''
        return f'{op}{cond} {names(i.rn) + ", " if i.rn is not None else ""}#{i.target}'
    if op in ('nop', 'yield', 'wfe', 'wfi', 'sev', 'clrex'):
        return op
    if op in ('udf', 'dsb', 'dmb', 'isb', 'dbg'):
        return f'{op} #{i.imm}'
    if op == 'mrs':
        return f'mrs {names(i.rd)}, apsr'
    if op == 'msr':
        return f'msr apsr_{(None, "g", "nzcvq", "nzcvqg")[i.imm]}, {names(i.rn)}'
    if op in ('bfi', 'bfc', 'sbfx', 'ubfx'):
        return f'{op} {names(i.rd, i.rn)}, #{i.lsb}, #{i.width}'
    if op.startswith(('ssat', 'usat')):
        return f'{op} {names(i.rd)}, #{i.imm}, {names(i.rm)}{shift_text(i.shift)}'
    if op.startswith(('sxt', 'uxt')):
        return f'{op} {names(i.rd, i.rn, i.rm)}{f", ror #{i.imm}" if i.imm else ""}'
    if op == 'mov' and i.shift:
        kind, amount = i.shift
        return f'{kind}{s} {names(i.rd, i.rm)}' + ('' if kind == 'rrx' else f', #{amount}')
    if op in ('tst', 'teq', 'cmp', 'cmn'):
        s = ''
    imm = f', #{i.imm}' if i.imm is not None else ''
    return f'{op}{s} {names(i.rd, i.rt2, i.rn, i.rm, i.rs, i.ra)}{imm}{shift_text(i.shift)}'


SAMPLES = """
EB41 0431  adc r4, r1, r1, rrx
EB45 60EC  adc r0, r5, r12, asr #27
EB50 023B  adcs r2, r0, r11, rrx
EB56 6682  adcs r6, r6, r2, lsl #26
F15E 718E  adcs r1, lr, #18612224
F540 25AC  adc r5, r0, #352256
EB06 0B31  add r11, r6, r1, rrx
EB09 2B4E  add r11, r9, lr, lsl #9
EB15 013E  adds r1, r5, lr, rrx
EB19 7194  adds r1, r9, r4, lsr #30
F11E 1B4E  adds r11, lr, #5111886
F500 2503  add r5, r0, #536576
F60F 1371  adr r3, #2417
EA06 0431  and r4, r6, r1, rrx
EA06 45E8  and r5, r6, r8, asr #19
EA14 0C3A  ands r12, r4, r10, rrx
EA16 1E0B  ands lr, r6, r11, lsl #4
F400 1CEA  and r12, r0, #1916928
F410 450F  ands r5, r0, #36608
FA48 F304  asr r3, r8, r4
FA57 F601  asrs r6, r7, r1
F000 A000  beq #262144
F000 8800  beq #524288
F47F AFFE  bne #-4
F000 983A  b #8388724
F000 990D  b #8389146
F000 9F06  b #8392204
F36F 1C1A  bfc r12, #4, #23
F366 110E  bfi r1, r6, #4, #11
EA27 0EBE  bic lr, r7, lr, ror #2
EA2A 0236  bic r2, r10, r6, rrx
EA36 7A06  bics r10, r6, r6, lsl #28
EA3C 0C3B  bics r12, r12, r11, rrx
F03E 7207  bics r2, lr, #35389440
F420 7A7B  bic r10, r0, #1004
F000 F2C3  bl #4195718
F000 F308  bl #4195856
F000 F608  bl #4197392
F000 CC10  blx #8390688
F001 C40E  blx #12589084
F002 C114  blx #12591656
F3BF 8F2F  clrex
EB18 1F34  cmn r8, r4, ror #4
F11D 3F07  cmn sp, #117901063
EBBB 0F76  cmp r11, r6, ror #1
F1BD 6F06  cmp sp, #140509184
F3BF 8F5B  dmb #11
F3BF 8F4F  dsb #15
EA86 2AF0  eor r10, r6, r0, ror #11
EA97 7220  eors r2, r7, r0, asr #28
F480 0CB2  eor r12, r0, #5832704
F490 7309  eors r3, r0, #548
F3BF 8F6F  isb #15
E898 5D85  ldm r8, {r0, r2, r7, r8, r10, r11, r12, lr}
E8BA 09A0  ldm r10!, {r5, r7, r8, r11}
E8BD 8010  ldm sp!, {r4, pc}
E919 5DE6  ldmdb r9, {r1, r2, r5, r6, r7, r8, r10, r11, r12, lr}
E939 0513  ldmdb r9!, {r0, r1, r4, r8, r10}
F857 5904  ldr r5, [r7], #-4
F857 FB98  ldr pc, [r7], #152
F858 FF21  ldr pc, [r8, #33]!
F859 6008  ldr r6, [r9, r8]
F85A 4DDD  ldr r4, [r10, #-221]!
F85C 0E03  ldrt r0, [r12, #3]
F85F 6D0E  ldr r6, [pc, #-3342]
F8DB 6DF2  ldr r6, [r11, #3570]
F8DF F004  ldr pc, [pc, #4]
F818 600A  ldrb r6, [r8, r10]
F818 7E3E  ldrbt r7, [r8, #62]
F818 EDAF  ldrb lr, [r8, #-175]!
F819 2F85  ldrb r2, [r9, #133]!
F81A 2B33  ldrb r2, [r10], #51
F81A 5901  ldrb r5, [r10], #-1
F81F 4403  ldrb r4, [pc, #-1027]
F89B 740F  ldrb r7, [r11, #1039]
E879 0608  ldrd r0, r6, [r9], #-32
E8F9 0891  ldrd r0, r8, [r9], #580
E95C 020D  ldrd r0, r2, [r12, #-52]
E976 206F  ldrd r2, r0, [r6, #-444]!
E9DB A50E  ldrd r10, r5, [r11, #56]
E9F7 2A4D  ldrd r2, r10, [r7, #308]!
E851 0F01  ldrex r0, [r1, #4]
E85A 2FE3  ldrex r2, [r10, #908]
E8D1 0F4F  ldrexb r0, [r1]
E8D1 237F  ldrexd r2, r3, [r1]
E8D1 0F5F  ldrexh r0, [r1]
F838 4E3D  ldrht r4, [r8, #61]
F838 6D07  ldrh r6, [r8, #-7]!
F839 2F98  ldrh r2, [r9, #152]!
F83A 0949  ldrh r0, [r10], #-73
F83B 7B0F  ldrh r7, [r11], #15
F83D 000B  ldrh r0, [sp, r11]
F83F 380E  ldrh r3, [pc, #-2062]
F8BB 64C4  ldrh r6, [r11, #1220]
F918 3004  ldrsb r3, [r8, r4]
F919 3905  ldrsb r3, [r9], #-5
F919 4B1B  ldrsb r4, [r9], #27
F919 5FBE  ldrsb r5, [r9, #190]!
F91A 3D21  ldrsb r3, [r10, #-33]!
F91A 8E4A  ldrsbt r8, [r10, #74]
F91F 3DBB  ldrsb r3, [pc, #-3515]
F99C 1449  ldrsb r1, [r12, #1097]
F936 EE0D  ldrsht lr, [r6, #13]
F938 390C  ldrsh r3, [r8], #-12
F938 AB0F  ldrsh r10, [r8], #15
F939 4F57  ldrsh r4, [r9, #87]!
F93A CD0D  ldrsh r12, [r10, #-13]!
F93B 600E  ldrsh r6, [r11, lr]
F93F 3BED  ldrsh r3, [pc, #-3053]
F9BC BF00  ldrsh r11, [r12, #3840]
FA05 F50E  lsl r5, r5, lr
FA17 F50E  lsls r5, r7, lr
FA27 F805  lsr r8, r7, r5
FA37 F305  lsrs r3, r7, r5
FB08 7105  mla r1, r8, r5, r7
FB06 201E  mls r0, r6, lr, r2
EA4F 3607  lsl r6, r7, #12
EA5F 38A8  asrs r8, r8, #14
F04F 30FF  mov r0, #4294967295
F44F 0C29  mov r12, #11075584
F45F 0503  movs r5, #8585216
F2CF 74C5  movt r4, #63429
F24F 7204  movw r2, #63236
F3EF 8000  mrs r0, apsr
F3EF 8200  mrs r2, apsr
FB06 F308  mul r3, r6, r8
EA6F 390B  mvn r9, r11, lsl #12
EA7F 3836  mvns r8, r6, ror #12
F46F 0A03  mvn r10, #8585216
F47F 03AD  mvns r3, #5668864
F3AF 8000  nop
F3AF 8059  nop
EA64 0630  orn r6, r4, r0, rrx
EA66 7708  orn r7, r6, r8, lsl #28
EA76 013A  orns r1, r6, r10, rrx
EA77 1817  orns r8, r7, r7, lsr #4
F07C 28F8  orns r8, r12, #4160813056
F460 10E4  orn r0, r0, #1867776
EA46 25E6  orr r5, r6, r6, asr #11
EA57 2100  orrs r1, r7, r0, lsl #8
F05E 5CB9  orrs r12, lr, #387973120
F440 448A  orr r4, r0, #17664
EAC6 1C4B  pkhbt r12, r6, r11, lsl #5
EAC5 7EA5  pkhtb lr, r5, r5, asr #30
F816 F004  pld [r6, r4]
F81F F61F  pld [pc, #-1567]
F89B F379  pld [r11, #889]
F835 FCDC  pldw [r5, #-220]
F83D F002  pldw [sp, r2]
F8B8 FF81  pldw [r8, #3969]
F919 F002  pli [r9, r2]
F91F F7DB  pli [pc, #-2011]
F99B FA84  pli [r11, #2692]
FA8A F88E  qadd r8, lr, r10
FA93 FE16  qadd16 lr, r3, r6
FA86 F911  qadd8 r9, r6, r1
FAA7 F81B  qasx r8, r7, r11
FA84 FE9B  qdadd lr, r11, r4
FA85 F9B1  qdsub r9, r1, r5
FAE7 F711  qsax r7, r7, r1
FA85 FCA8  qsub r12, r8, r5
FAD3 FA15  qsub16 r10, r3, r5
FAC5 FA16  qsub8 r10, r5, r6
FA9C F4AC  rbit r4, r12
FA96 F586  rev r5, r6
FA96 F5B6  revsh r5, r6
FA66 F10C  ror r1, r6, r12
FA76 F90C  rors r9, r6, r12
EBC2 0835  rsb r8, r2, r5, rrx
EBC7 233B  rsb r3, r7, r11, ror #8
EBD7 1408  rsbs r4, r7, r8, lsl #4
F1CE 32EE  rsb r2, lr, #4008636142
F5D0 3106  rsbs r1, r0, #137216
FA98 F005  sadd16 r0, r8, r5
FA87 F802  sadd8 r8, r7, r2
FAA6 F007  sasx r0, r6, r7
EB62 0E38  sbc lr, r2, r8, rrx
EB67 418E  sbc r1, r7, lr, lsl #18
EB72 0832  sbcs r8, r2, r2, rrx
EB76 1965  sbcs r9, r6, r5, asr #5
F17E 2804  sbcs r8, lr, #67109888
F560 2905  sbc r9, r0, #544768
F345 7300  sbfx r3, r5, #28, #1
FAA6 F78A  sel r7, r6, r10
FA93 FB28  shadd16 r11, r3, r8
FA84 FA29  shadd8 r10, r4, r9
FAA7 FE23  shasx lr, r7, r3
FAE8 F828  shsax r8, r8, r8
FAD7 F728  shsub16 r7, r7, r8
FAC5 F22A  shsub8 r2, r5, r10
FB17 B10E  smlabb r1, r7, lr, r11
FB18 3819  smlabt r8, r8, r9, r3
FB27 1707  smlad r7, r7, r7, r1
FB26 8C1A  smladx r12, r6, r10, r8
FBC6 6106  smlal r6, r1, r6, r6
FBC6 A588  smlalbb r10, r5, r6, r8
FBC9 1992  smlalbt r1, r9, r9, r2
FBC2 6CC9  smlald r6, r12, r2, r9
FBC6 AEDB  smlaldx r10, lr, r6, r11
FBCA 5CAC  smlaltb r5, r12, r10, r12
FBCB 1EB4  smlaltt r1, lr, r11, r4
FB15 3A27  smlatb r10, r5, r7, r3
FB18 2932  smlatt r9, r8, r2, r2
FB36 0901  smlawb r9, r6, r1, r0
FB36 0917  smlawt r9, r6, r7, r0
FB46 C00A  smlsd r0, r6, r10, r12
FB48 661E  smlsdx r6, r8, lr, r6
FBD7 E0C3  smlsld lr, r0, r7, r3
FBD8 6ED9  smlsldx r6, lr, r8, r9
FB56 A009  smmla r0, r6, r9, r10
FB55 8919  smmlar r9, r5, r9, r8
FB67 420C  smmls r2, r7, r12, r4
FB66 4E1B  smmlsr lr, r6, r11, r4
FB58 F40B  smmul r4, r8, r11
FB56 F112  smmulr r1, r6, r2
FB27 F70A  smuad r7, r7, r10
FB28 F113  smuadx r1, r8, r3
FB16 FA05  smulbb r10, r6, r5
FB17 FA15  smulbt r10, r7, r5
FB87 6807  smull r6, r8, r7, r7
FB17 F626  smultb r6, r7, r6
FB15 F030  smultt r0, r5, r0
FB35 F006  smulwb r0, r5, r6
FB38 FB16  smulwt r11, r8, r6
FB48 FC04  smusd r12, r8, r4
FB49 F219  smusdx r2, r9, r9
F30C 7A04  ssat r10, #5, r12, lsl #28
F326 0B0A  ssat16 r11, #11, r6
FAE6 F502  ssax r5, r6, r2
FAD6 F30B  ssub16 r3, r6, r11
FAC6 FA09  ssub8 r10, r6, r9
E889 1C00  stm r9, {r10, r11, r12}
E8A9 5C5C  stm r9!, {r2, r3, r4, r6, r10, r11, r12, lr}
E909 5804  stmdb r9, {r2, r11, r12, lr}
E92A 5A3C  stmdb r10!, {r2, r3, r4, r5, r9, r11, r12, lr}
E92D 4FF0  stmdb sp!, {r4, r5, r6, r7, r8, r9, r10, r11, lr}
F848 0F65  str r0, [r8, #101]!
F848 194E  str r1, [r8], #-78
F848 CC0C  str r12, [r8, #-12]
F84A 6D40  str r6, [r10, #-64]!
F84A B001  str r11, [r10, r1]
F84C 3B0A  str r3, [r12], #10
F84D 2E1B  strt r2, [sp, #27]
F8CA 14ED  str r1, [r10, #1261]
F805 1007  strb r1, [r5, r7]
F805 BC02  strb r11, [r5, #-2]
F809 CE06  strbt r12, [r9, #6]
F80A 2D00  strb r2, [r10, #-0]!
F80A 3F0B  strb r3, [r10, #11]!
F80A 595E  strb r5, [r10], #-94
F80A CBE7  strb r12, [r10], #231
F888 7F3A  strb r7, [r8, #3898]
E869 700B  strd r7, r0, [r9], #-44
E8E9 B10A  strd r11, r1, [r9], #40
E949 63F3  strd r6, r3, [r9, #-972]
E966 5709  strd r5, r7, [r6, #-36]!
E96D 8704  strd r8, r7, [sp, #-16]!
E9C9 3B48  strd r3, r11, [r9, #288]
E9E8 118D  strd r1, r1, [r8, #564]!
E849 1207  strex r2, r1, [r9, #28]
E8C1 0F42  strexb r2, r0, [r1]
E8C2 CF41  strexb r1, r12, [r2]
E8C1 2374  strexd r4, r2, r3, [r1]
E8C8 697A  strexd r10, r6, r9, [r8]
E8C1 0F52  strexh r2, r0, [r1]
E8C6 7F51  strexh r1, r7, [r6]
F827 800B  strh r8, [r7, r11]
F828 3F08  strh r3, [r8, #8]!
F829 1C02  strh r1, [r9, #-2]
F829 39D2  strh r3, [r9], #-210
F82A 0B61  strh r0, [r10], #97
F82A 3EDF  strht r3, [r10, #223]
F82A 7D06  strh r7, [r10, #-6]!
F8A9 2F03  strh r2, [r9, #3843]
EBA9 0239  sub r2, r9, r9, rrx
EBA9 2609  sub r6, r9, r9, lsl #8
EBB6 0A34  subs r10, r6, r4, rrx
EBB9 1846  subs r8, r9, r6, lsl #5
F2AE 4BF0  sub r11, lr, #1264
F5B0 050E  subs r5, r0, #9306112
FA47 F1B9  sxtab r1, r7, r9, ror #24
FA25 F785  sxtab16 r7, r5, r5
FA08 F381  sxtah r3, r8, r1
FA4F F787  sxtb r7, r7
FA2F FC86  sxtb16 r12, r6
FA0F F581  sxth r5, r1
E8D1 F002  tbb [r1, r2]
E8DE F001  tbb [lr, r1]
E8D1 F012  tbh [r1, r2, lsl #1]
E8DF F011  tbh [pc, r1, lsl #1]
EA96 2F02  teq r6, r2, lsl #8
F491 1FF3  teq r1, #1990656
EA15 1F06  tst r5, r6, lsl #4
F410 2FA8  tst r0, #344064
FA98 F44A  uadd16 r4, r8, r10
FA89 F54C  uadd8 r5, r9, r12
FAA7 F146  uasx r1, r7, r6
F3C6 0253  ubfx r2, r6, #1, #20
F7FB AF03  udf #48899
FA98 FC6A  uhadd16 r12, r8, r10
FA84 FB61  uhadd8 r11, r4, r1
FAA3 FB66  uhasx r11, r3, r6
FAEA F466  uhsax r4, r10, r6
FAD9 FE6A  uhsub16 lr, r9, r10
FAC8 F761  uhsub8 r7, r8, r1
FBE8 B166  umaal r11, r1, r8, r6
FBE6 6201  umlal r6, r2, r6, r1
FBA7 2807  umull r2, r8, r7, r7
FA95 FC55  uqadd16 r12, r5, r5
FA8A F157  uqadd8 r1, r10, r7
FAAE F85A  uqasx r8, lr, r10
FAE6 F75C  uqsax r7, r6, r12
FAD8 FC52  uqsub16 r12, r8, r2
FAC6 FC54  uqsub8 r12, r6, r4
FB77 F709  usad8 r7, r7, r9
FB78 030C  usada8 r3, r8, r12, r0
F3A0 1CD5  usat r12, #21, r0, asr #7
F3A6 0B0F  usat16 r11, #15, r6
FAE7 F84A  usax r8, r7, r10
FAD8 FA40  usub16 r10, r8, r0
FAC9 FC4E  usub8 r12, r9, lr
FA56 F9AA  uxtab r9, r6, r10, ror #16
FA39 F8A2  uxtab16 r8, r9, r2, ror #16
FA16 F789  uxtah r7, r6, r9
FA5F F686  uxtb r6, r6
FA3F FB88  uxtb16 r11, r8
FA1F F7AA  uxth r7, r10, ror #16
F3AF 8002  wfe
"""


class SampleTest(unittest.TestCase):
    def test_every_operation(self):
        seen = set()
        for line in SAMPLES.strip().splitlines():
            code, want = line.split('  ', 1)
            insn = spelling(*(int(piece, 16) for piece in code.split()))
            self.assertIsNotNone(insn, line)
            self.assertEqual(text(insn), want, line)
            self.assertEqual(insn.size, 4)
            seen.add(insn.op)
        self.assertGreater(len(seen), 160)

    def test_length(self):
        # the first five bits decide, nothing else
        for hw1 in range(0x10000):
            self.assertEqual(is_wide(hw1), hw1 >> 11 in (0b11101, 0b11110, 0b11111))

    def test_undefined_and_unpredictable(self):
        for pieces in ((0xF7FF, 0x8000),        # SMC: the operating system's
                       (0xF04F, 0x3D00),        # writes sp from a constant
                       (0xE8BD, 0x2010),        # pops sp from a list
                       (0xF851, 0x1B04),        # loads r1 and moves r1
                       (0xFB90, 0xF1F1)):       # SDIV: not on the Vita's processor
            self.assertIsNone(spelling(*pieces), '%04X %04X' % pieces)
        self.assertEqual(spelling(0xFB90, 0xF1F1, isa.V7A | {thumb2.DIV}).op, 'SDIV')

    def test_older_thumb_is_left_to_the_base(self):
        for hw1 in (0x4770, 0xB510, 0x2001, 0x6808, 0xD0FE, 0xE7FE, 0xDF01):     # bx lr, push, movs, ldr, beq, b, svc
            self.assertIsNone(decode(hw1))

    def test_not_on_older_processors(self):
        for pieces in ((0xF04F, 0x30FF), (0xBF08, 0), (0xB100, 0)):
            self.assertIsNone(decode(*pieces, arch=frozenset()))

    def test_floating_point_is_recognised(self):
        for pieces, ext in (((0xEE30, 0x0A20), 'vfp'), ((0xEF00, 0x0840), 'neon'), ((0xF920, 0x078F), 'neon'),
                            ((0xEE1D, 0x0F70), 'cp15'), ((0xED2D, 0x8B02), 'vfp')):
            self.assertEqual(spelling(*pieces).ext, ext)


class ImmediateTest(unittest.TestCase):
    def test_patterns(self):
        self.assertEqual(expand_imm(0x0AB), (0xAB, None))
        self.assertEqual(expand_imm(0x1AB), (0x00AB00AB, None))
        self.assertEqual(expand_imm(0x2AB), (0xAB00AB00, None))
        self.assertEqual(expand_imm(0x3AB), (0xABABABAB, None))
        self.assertEqual(expand_imm(0x100), (None, None))

    def test_turned(self):
        # 1bcdefgh turned right by 8 to 31, and the top bit as carry
        for turn in range(8, 32):
            for low in (0, 1, 0x55, 0x7F):
                value, carry = expand_imm(turn << 7 | low)
                self.assertEqual(value, (0x80 | low) << (32 - turn))
                self.assertEqual(carry, value >> 31)


class ItTest(unittest.TestCase):
    def test_all_forms(self):
        for low in range(1, 256):
            first, mask = low >> 4, low & 15
            if not mask:
                continue
            insn = spelling(0xBF00 | low)
            count = 4 - [mask >> n & 1 for n in range(4)].index(1)
            if first == 15 or (first == 14 and count > 1 and mask >> (5 - count) != 0):
                self.assertIsNone(insn)
                continue
            self.assertEqual(len(insn.it), count)
            self.assertEqual(insn.it[0], first)
            for n, cond in enumerate(insn.it[1:]):
                self.assertEqual(cond, first & 14 | mask >> (3 - n) & 1)

    def walk(self, *pieces):
        data = b''.join(p.to_bytes(2, 'little') for p in pieces)
        image = flow.Image([flow.Segment(0x1000, data, code=True)])
        return flow.Finder(image, isa.V7A).walk(0x1000, True)

    def test_the_walker_hands_the_conditions_out(self):
        # ITE EQ; moveq r0,#1; movne r0,#0; adds r0,r0,#1; bx lr
        f = self.walk(0xBF0C, 0x2001, 0x2000, 0x1C40, 0x4770)
        self.assertEqual([(i.op, i.cond, i.sets_flags) for _, i in sorted(f.code.items())],
                         [('IT', 14, False), ('MOV', 0, False), ('MOV', 1, False), ('ADD', 14, True), ('BX', 14, False)])
        self.assertFalse(f.bad)

    def test_compares_and_wide_ones_still_set_flags(self):
        # ITTT GT; cmpgt r1,#0; addsgt.w r0,r1,r2; bxgt lr; movs r0,#0; bx lr
        f = self.walk(0xBFC2, 0x2900, 0xEB11, 0x0002, 0x4770, 0x2000, 0x4770)
        self.assertEqual([(i.op, i.cond, i.sets_flags) for _, i in sorted(f.code.items())],
                         [('IT', 14, False), ('CMP', 12, True), ('ADD', 12, True), ('BX', 12, False), ('MOV', 14, True), ('BX', 14, False)])

    def test_jump_on_zero_goes_both_ways(self):
        f = self.walk(0xB108, 0x2001, 0x4770, 0x4770)       # cbz r0, +2
        self.assertEqual(sorted(f.code), [0x1000, 0x1002, 0x1004, 0x1006])
        self.assertEqual(f.next(0x1000), 0x1002)

    def test_table_of_bytes(self):
        # cmp r0,#2; bhi end; tbb [pc,r0]; .byte 2,3,2,0; bx lr; movs r0,#1; end: bx lr
        f = self.walk(0x2802, 0xD805, 0xE8DF, 0xF000, 0x0302, 0x0002, 0x4770, 0x2001, 0x4770)
        self.assertEqual(f.tables, {0x1004: [0x100C, 0x100E]})
        self.assertFalse(f.bad or f.unknown)

    def test_table_behind_a_conditional_return(self):
        # cmp r1,#1; it hi; bxhi lr; tbb [pc,r1]; .byte 2,3,4,4; bx lr; bx lr; bx lr      (the comparison leaves two cases,
        # the table alone would give three: so the comparison was found)
        f = self.walk(0x2901, 0xBF88, 0x4770, 0xE8DF, 0xF001, 0x0302, 0x0404, 0x4770, 0x4770, 0x4770)
        self.assertEqual(f.tables, {0x1006: [0x100E, 0x1010]})

    def test_table_by_a_copy_of_the_compared_register(self):
        # mov r1,r0; cmp r0,#1; bhi end; tbb [pc,r1]; .byte 2,3,4,4; bx lr; bx lr; bx lr; end: bx lr
        f = self.walk(0x4601, 0x2801, 0xD806, 0xE8DF, 0xF001, 0x0302, 0x0404, 0x4770, 0x4770, 0x4770, 0x4770)
        self.assertEqual(f.tables, {0x1006: [0x100E, 0x1010]})
        # mov r1,r0; str r1,[sp,#4]; cmp r0,#1; bhi end; ldr r1,[sp,#4]; tbb [pc,r1]; .byte 1,2; bx lr; end: bx lr
        f = self.walk(0x4601, 0x9101, 0x2801, 0xD805, 0x9901, 0xE8DF, 0xF001, 0x0201, 0x4770, 0x4770)
        self.assertEqual(f.tables, {0x100A: [0x1010, 0x1012]})

    def test_table_without_a_comparison(self):
        """The author ruled the other cases out (__builtin_unreachable), so only the table says where it ends"""
        # tbb [pc,r0]; .byte 2,4,2,0; case 0: movs r0,#1; bx lr; case 1: movs r0,#2; bx lr
        f = self.walk(0xE8DF, 0xF000, 0x0402, 0x0002, 0x2001, 0x4770, 0x2002, 0x4770)
        self.assertEqual((f.tables, f.unknown), ({0x1000: [0x1008, 0x100C]}, set()))
        self.assertEqual(f.data, {0x1004, 0x1006})          # (the table's bytes are data: no function begins there)

    def test_a_table_by_two_halves_of_its_address(self):
        """cmp r0, #2; bhi; movw r2, movt r2: the table; ldr.w pc, [r2, r0, lsl #2]"""
        code = b''.join(h.to_bytes(2, 'little') for h in (0x2802, 0xD805, 0xF242, 0x0200, 0xF2C8, 0x1200, 0xF852, 0xF020, 0x4770, 0x4770, 0x4770))
        table = b''.join(v.to_bytes(4, 'little') for v in (0x1011, 0x1013, 0x1011))
        image = flow.Image([flow.Segment(0x1000, code, code=True), flow.Segment(0x81002000, table, constant=True)])
        f = flow.Finder(image, isa.V7A).walk(0x1000, True)
        self.assertEqual((f.tables, f.unknown), ({0x100C: [0x1010, 0x1012]}, set()))

    def test_pop_into_pc_is_a_return(self):
        """pop.w {r4, pc} and pop {r4, pc}; but LDM into PC from elsewhere is a jump nobody can follow"""
        for halves, kind in (((0xE8BD, 0x8010), 'return'), ((0xBD10, 0), 'return'), ((0xE8B1, 0x8010), 'computed')):
            insn = isa.decode_at(lambda a: halves[a >> 1 & 1], lambda a: 0, 0, True, isa.V7A)
            self.assertEqual(insn.flow, kind, halves)

    def test_a_call_in_a_block_may_not_be_made(self):
        """Nonsense behind a call: it never comes back. Behind a call under IT's condition the code must go on"""
        nonsense = 0xB600, 0
        f = self.walk(0xBF00, 0xF000, 0xF802, *nonsense, 0x4770, 0x4770)         # nop; bl 100a
        self.assertEqual((f.lost, f.bad, f.next(0x1002)), ({0x1002}, {}, None))
        f = self.walk(0xBF18, 0xF000, 0xF802, *nonsense, 0x4770, 0x4770)         # it ne; blne 100a
        self.assertEqual((f.lost, set(f.bad)), (set(), {0x1006}))

    def test_a_trap_ends_a_path_unless_it_is_conditional(self):
        f = self.walk(0x2000, 0xDEFE)                       # movs r0,#0; udf #254
        self.assertEqual((sorted(f.code), f.bad, f.next(0x1002)), ([0x1000, 0x1002], {}, None))
        f = self.walk(0xBF18, 0xDEFE, 0x4770)               # it ne; udfne #254; bx lr
        self.assertEqual((sorted(f.code), f.bad, f.next(0x1002)), ([0x1000, 0x1002, 0x1004], {}, 0x1004))


class RegisterTest(unittest.TestCase):
    def check(self, pieces, reads, writes):
        insn = decode(*pieces)
        self.assertEqual((insn.reads, insn.writes), (sum(1 << r for r in reads), sum(1 << r for r in writes)), insn.op)

    def test_reads_and_writes(self):
        self.check((0xEB01, 0x0002), (1, 2), (0,))              # add.w r0, r1, r2
        self.check((0xF851, 0x0B04), (1,), (0, 1))              # ldr r0, [r1], #4
        self.check((0xF841, 0x0B04), (0, 1), (1,))              # str r0, [r1], #4
        self.check((0xE92D, 0x4010), (4, 13, 14), (13,))        # push.w {r4, lr}
        self.check((0xE8BD, 0x8010), (13,), (4, 13, 15))        # pop.w {r4, pc}
        self.check((0xFBC2, 0x0103), (0, 1, 2, 3), (0, 1))      # smlal r0, r1, r2, r3
        self.check((0xF2C1, 0x2034), (0,), (0,))                # movt r0, #4660
        self.check((0xF361, 0x0007), (0, 1), (0,))              # bfi r0, r1, #0, #8
        self.check((0xE841, 0x2000), (1, 2), (0,))              # strex r0, r2, [r1]
        self.check((0xE9D1, 0x2300), (1,), (2, 3))              # ldrd r2, r3, [r1]
        self.check((0xF000, 0xF800), (), (14, 15))              # bl


@unittest.skipUnless(LLVM_MC, 'llvm-mc is not on this machine: the comparison of 20,000 random words with LLVM was LEFT OUT')
class LiveTest(unittest.TestCase):
    """The decoder against LLVM on random words. LLVM is more lenient (it accepts bits that should be
    zero), so only this is asked: whatever both accept must read the same, and whatever LLVM calls
    invalid the decoder must not accept."""

    def disassemble(self, words):
        lines = []
        for w in words:
            lines.append('[' + ' '.join('0x%02x' % (w >> n & 255) for n in (16, 24, 0, 8)) + ']')
        run = subprocess.run([LLVM_MC, '-disassemble', '-triple=thumbv7a-none-eabi', '-mcpu=cortex-a9', '-mattr=-hwdiv'],
                             input='\n'.join(lines), capture_output=True, text=True)
        bad = {int(m[1]) - 1 for m in re.finditer(r'^<stdin>:(\d+):\d+: warning: invalid', run.stderr, re.M)}
        out = iter([t for t in run.stdout.splitlines() if t.strip() and not t.strip().startswith('.')])
        return [None if n in bad else next(out) for n in range(len(words))]

    @staticmethod
    def plain(line):
        line = re.sub(r'\s+', ' ', line.split('@')[0]).strip()
        line = re.sub(r'^(\w+)\.w\b', r'\1', line)
        line = re.sub(r'^pop\b', 'ldm sp!,', re.sub(r'^push\b', 'stmdb sp!,', line))
        line = re.sub(r'^(addw|subw)\b', lambda m: m[1][:3], line)
        return re.sub(r'#0x([0-9a-f]+)', lambda m: f'#{int(m[1], 16)}', line)

    def test_random_words(self):
        rng = random.Random(20261222)
        words = []
        while len(words) < 20000:
            word = rng.choice((0xE800, 0xF000, 0xF800)) << 16 | rng.getrandbits(27)
            if rng.random() < .4:
                word |= 0xF000
            insn = spelling(word >> 16, word & 0xFFFF)
            if not (insn and insn.ext):
                words.append(word)
        compared = 0
        for word, theirs in zip(words, self.disassemble(words)):
            insn = spelling(word >> 16, word & 0xFFFF)
            if theirs is None:
                self.assertIsNone(insn, f'{word:08X}')
            elif insn and insn.op not in ('DSB', 'DMB', 'ISB', 'NOP'):      # LLVM names their numbers
                self.assertEqual(text(insn), self.plain(theirs), f'{word:08X}')
                compared += 1
        self.assertGreater(compared, 5000)


if __name__ == '__main__':
    unittest.main()
