// SPDX-License-Identifier: GPL-3.0-or-later
// ppu_isa.inc: every instruction of the PlayStation 3's main processor (PPU) that a game may use, and
// how to recognise it. Read by C++ (interpreter, tests) through the macros below and by Python
// (tools/ps3/ppu_isa.py) as text, so there is one list. One entry per pair of brackets; keep that form.
//
// Sources: the public PowerPC User Instruction Set Architecture 2.02 and the AltiVec Programming
// Environments Manual; lvlx to stvrxl are the Cell's own (Cell Broadband Engine Handbook, appendix A).
//
//   D(name, primary)       settled by the leftmost 6 bits
//   DS(name, primary, x)   and the last 2 bits
//   MD(name, x)            primary 30 and bits 27-29 (x < 8) or 27-30 (x >= 8, rldcl and rldcr)
//   X(name, primary, x)    and bits 21-30
//   XO(name, x)            primary 31 and bits 22-30 (bit 21 asks for the overflow flag)
//   XS(name, x)            primary 31 and bits 21-29 (bit 30 is part of the shift count)
//   A(name, primary, x)    and bits 26-30
//   VA(name, x)            primary 4 and bits 26-31
//   VX(name, x)            primary 4 and bits 21-31
//   VC(name, x)            primary 4 and bits 22-31 (bit 21 asks for CR6)
// Control flow (b, bc, bclr, bcctr, sc) has entries too, but no op_ function: the translator and the
// interpreter do those themselves.

// ---- whole numbers
D(mulli, 7) D(subfic, 8) D(cmpli, 10) D(cmpi, 11) D(addic, 12) D(addic_rc, 13) D(addi, 14) D(addis, 15)
D(rlwimi, 20) D(rlwinm, 21) D(rlwnm, 23) D(ori, 24) D(oris, 25) D(xori, 26) D(xoris, 27) D(andi_rc, 28) D(andis_rc, 29)
MD(rldicl, 0) MD(rldicr, 1) MD(rldic, 2) MD(rldimi, 3) MD(rldcl, 8) MD(rldcr, 9)
XO(subfc, 8) XO(mulhdu, 9) XO(addc, 10) XO(mulhwu, 11) XO(subf, 40) XO(mulhd, 73) XO(mulhw, 75) XO(neg, 104)
XO(subfe, 136) XO(adde, 138) XO(subfze, 200) XO(addze, 202) XO(subfme, 232) XO(mulld, 233) XO(addme, 234) XO(mullw, 235)
XO(add, 266) XO(divdu, 457) XO(divwu, 459) XO(divd, 489) XO(divw, 491)
X(cmp, 31, 0) X(cmpl, 31, 32) X(slw, 31, 24) X(cntlzw, 31, 26) X(sld, 31, 27) X(and_, 31, 28) X(cntlzd, 31, 58) X(andc, 31, 60)
X(nor, 31, 124) X(eqv, 31, 284) X(xor_, 31, 316) X(orc, 31, 412) X(or_, 31, 444) X(nand, 31, 476)
X(srw, 31, 536) X(srd, 31, 539) X(sraw, 31, 792) X(srad, 31, 794) X(srawi, 31, 824) XS(sradi, 413)
X(extsh, 31, 922) X(extsb, 31, 954) X(extsw, 31, 986)

// ---- condition register, special registers
X(mcrf, 19, 0) X(crnor, 19, 33) X(crandc, 19, 129) X(crxor, 19, 193) X(crnand, 19, 225) X(crand, 19, 257) X(creqv, 19, 289)
X(crorc, 19, 417) X(cror, 19, 449) X(mfcr, 31, 19) X(mtcrf, 31, 144) X(mfspr, 31, 339) X(mtspr, 31, 467) X(mftb, 31, 371)

// ---- memory
D(lwz, 32) D(lwzu, 33) D(lbz, 34) D(lbzu, 35) D(stw, 36) D(stwu, 37) D(stb, 38) D(stbu, 39) D(lhz, 40) D(lhzu, 41) D(lha, 42)
D(lhau, 43) D(sth, 44) D(sthu, 45) D(lmw, 46) D(stmw, 47) D(lfs, 48) D(lfsu, 49) D(lfd, 50) D(lfdu, 51) D(stfs, 52) D(stfsu, 53)
D(stfd, 54) D(stfdu, 55) DS(ld, 58, 0) DS(ldu, 58, 1) DS(lwa, 58, 2) DS(std, 62, 0) DS(stdu, 62, 1)
X(ldx, 31, 21) X(ldux, 31, 53) X(lwzx, 31, 23) X(lwzux, 31, 55) X(lbzx, 31, 87) X(lbzux, 31, 119) X(lhzx, 31, 279) X(lhzux, 31, 311)
X(lhax, 31, 343) X(lhaux, 31, 375) X(lwax, 31, 341) X(lwaux, 31, 373) X(stdx, 31, 149) X(stdux, 31, 181) X(stwx, 31, 151)
X(stwux, 31, 183) X(stbx, 31, 215) X(stbux, 31, 247) X(sthx, 31, 407) X(sthux, 31, 439)
X(lwbrx, 31, 534) X(lhbrx, 31, 790) X(ldbrx, 31, 532) X(stwbrx, 31, 662) X(sthbrx, 31, 918) X(stdbrx, 31, 660)
X(lfsx, 31, 535) X(lfsux, 31, 567) X(lfdx, 31, 599) X(lfdux, 31, 631) X(stfsx, 31, 663) X(stfsux, 31, 695) X(stfdx, 31, 727)
X(stfdux, 31, 759) X(stfiwx, 31, 983) X(lswi, 31, 597) X(lswx, 31, 533) X(stswi, 31, 725) X(stswx, 31, 661)
X(lwarx, 31, 20) X(ldarx, 31, 84) X(stwcx, 31, 150) X(stdcx, 31, 214)
X(dcbz, 31, 1014) X(dcbst, 31, 54) X(dcbf, 31, 86) X(dcbtst, 31, 246) X(dcbt, 31, 278) X(icbi, 31, 982)
X(sync, 31, 598) X(eieio, 31, 854) X(isync, 19, 150)

// ---- floating point
A(fdivs, 59, 18) A(fsubs, 59, 20) A(fadds, 59, 21) A(fsqrts, 59, 22) A(fres, 59, 24) A(fmuls, 59, 25) A(fmsubs, 59, 28)
A(fmadds, 59, 29) A(fnmsubs, 59, 30) A(fnmadds, 59, 31)
A(fdiv, 63, 18) A(fsub, 63, 20) A(fadd, 63, 21) A(fsqrt, 63, 22) A(fsel, 63, 23) A(fmul, 63, 25) A(frsqrte, 63, 26) A(fmsub, 63, 28)
A(fmadd, 63, 29) A(fnmsub, 63, 30) A(fnmadd, 63, 31)
X(fcmpu, 63, 0) X(frsp, 63, 12) X(fctiw, 63, 14) X(fctiwz, 63, 15) X(fcmpo, 63, 32) X(mtfsb1, 63, 38) X(fneg, 63, 40) X(mcrfs, 63, 64)
X(mtfsb0, 63, 70) X(fmr, 63, 72) X(mtfsfi, 63, 134) X(fnabs, 63, 136) X(fabs, 63, 264) X(mffs, 63, 583) X(mtfsf, 63, 711)
X(fctid, 63, 814) X(fctidz, 63, 815) X(fcfid, 63, 846)

// ---- vectors: memory
X(lvsl, 31, 6) X(lvsr, 31, 38) X(lvebx, 31, 7) X(lvehx, 31, 39) X(lvewx, 31, 71) X(lvx, 31, 103) X(lvxl, 31, 359)
X(stvebx, 31, 135) X(stvehx, 31, 167) X(stvewx, 31, 199) X(stvx, 31, 231) X(stvxl, 31, 487)
X(lvlx, 31, 519) X(lvlxl, 31, 775) X(lvrx, 31, 551) X(lvrxl, 31, 807) X(stvlx, 31, 647) X(stvlxl, 31, 903) X(stvrx, 31, 679) X(stvrxl, 31, 935)
X(dst, 31, 342) X(dstst, 31, 374) X(dss, 31, 822) VX(mfvscr, 1540) VX(mtvscr, 1604)
// ---- vectors: whole numbers
VX(vaddubm, 0) VX(vadduhm, 64) VX(vadduwm, 128) VX(vaddcuw, 384) VX(vaddubs, 512) VX(vadduhs, 576) VX(vadduws, 640) VX(vaddsbs, 768)
VX(vaddshs, 832) VX(vaddsws, 896) VX(vsububm, 1024) VX(vsubuhm, 1088) VX(vsubuwm, 1152) VX(vsubcuw, 1408) VX(vsububs, 1536)
VX(vsubuhs, 1600) VX(vsubuws, 1664) VX(vsubsbs, 1792) VX(vsubshs, 1856) VX(vsubsws, 1920)
VX(vmaxub, 2) VX(vmaxuh, 66) VX(vmaxuw, 130) VX(vmaxsb, 258) VX(vmaxsh, 322) VX(vmaxsw, 386) VX(vminub, 514) VX(vminuh, 578)
VX(vminuw, 642) VX(vminsb, 770) VX(vminsh, 834) VX(vminsw, 898) VX(vavgub, 1026) VX(vavguh, 1090) VX(vavguw, 1154)
VX(vavgsb, 1282) VX(vavgsh, 1346) VX(vavgsw, 1410)
VX(vmuloub, 8) VX(vmulouh, 72) VX(vmulosb, 264) VX(vmulosh, 328) VX(vmuleub, 520) VX(vmuleuh, 584) VX(vmulesb, 776) VX(vmulesh, 840)
VX(vsum4ubs, 1544) VX(vsum4sbs, 1800) VX(vsum4shs, 1608) VX(vsum2sws, 1672) VX(vsumsws, 1928)
VA(vmhaddshs, 32) VA(vmhraddshs, 33) VA(vmladduhm, 34) VA(vmsumubm, 36) VA(vmsummbm, 37) VA(vmsumuhm, 38) VA(vmsumuhs, 39)
VA(vmsumshm, 40) VA(vmsumshs, 41)
VX(vand, 1028) VX(vandc, 1092) VX(vor, 1156) VX(vxor, 1220) VX(vnor, 1284)
VX(vrlb, 4) VX(vrlh, 68) VX(vrlw, 132) VX(vslb, 260) VX(vslh, 324) VX(vslw, 388) VX(vsrb, 516) VX(vsrh, 580) VX(vsrw, 644)
VX(vsrab, 772) VX(vsrah, 836) VX(vsraw, 900) VX(vsl, 452) VX(vsr, 708) VX(vslo, 1036) VX(vsro, 1100)
// ---- vectors: moving parts around
VA(vsel, 42) VA(vperm, 43) VA(vsldoi, 44) VX(vspltb, 524) VX(vsplth, 588) VX(vspltw, 652) VX(vspltisb, 780) VX(vspltish, 844)
VX(vspltisw, 908) VX(vmrghb, 12) VX(vmrghh, 76) VX(vmrghw, 140) VX(vmrglb, 268) VX(vmrglh, 332) VX(vmrglw, 396)
VX(vpkuhum, 14) VX(vpkuwum, 78) VX(vpkuhus, 142) VX(vpkuwus, 206) VX(vpkshus, 270) VX(vpkswus, 334) VX(vpkshss, 398)
VX(vpkswss, 462) VX(vpkpx, 782) VX(vupkhsb, 526) VX(vupkhsh, 590) VX(vupklsb, 654) VX(vupklsh, 718) VX(vupkhpx, 846) VX(vupklpx, 974)
// ---- vectors: floating point
VX(vaddfp, 10) VX(vsubfp, 74) VX(vmaxfp, 1034) VX(vminfp, 1098) VA(vmaddfp, 46) VA(vnmsubfp, 47) VX(vrefp, 266) VX(vrsqrtefp, 330)
VX(vexptefp, 394) VX(vlogefp, 458) VX(vrfin, 522) VX(vrfiz, 586) VX(vrfip, 650) VX(vrfim, 714) VX(vcfux, 778) VX(vcfsx, 842)
VX(vctuxs, 906) VX(vctsxs, 970)
// ---- vectors: comparing
VC(vcmpequb, 6) VC(vcmpequh, 70) VC(vcmpequw, 134) VC(vcmpgtub, 518) VC(vcmpgtuh, 582) VC(vcmpgtuw, 646) VC(vcmpgtsb, 774)
VC(vcmpgtsh, 838) VC(vcmpgtsw, 902) VC(vcmpeqfp, 198) VC(vcmpgefp, 454) VC(vcmpgtfp, 710) VC(vcmpbfp, 966)

// ---- control flow
D(bc, 16) D(sc, 17) D(b, 18) X(bclr, 19, 16) X(bcctr, 19, 528) D(tdi, 2) D(twi, 3) X(tw, 31, 4) X(td, 31, 68)
