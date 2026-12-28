/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stands where ares has the cartridge's lock-out chip. RecompArch starts games without the console's own start-up
 * program, so nothing ever asks this chip: it answers with zeros. ares's folder ares/n64/cic isn't used. */
struct CIC {
  string model;

  auto power(bool reset) -> void {}
  auto readBit() -> n1 { return 0; }
  auto readNibble() -> n4 { return 0; }
  auto writeBit(n1) -> void {}
  auto writeNibble(n4) -> void {}
  auto serialize(serializer&) -> void {}
};

extern CIC cic;
