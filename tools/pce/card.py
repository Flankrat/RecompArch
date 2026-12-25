# SPDX-License-Identifier: GPL-3.0-or-later
"""A .pce file as the recompiler sees it: the same rules as runtime/retro_mesen/pce_card.h (the console's reader), and where
each bank of the processor's memory map lies in the card (as MesenCE b21adf2's PceMemoryManager maps them)."""

BANK, HEADER = 0x2000, 512
LARGEST = 0x440 * BANK
TURN = bytes(int("{:08b}".format(v)[::-1], 2) for v in range(256))
POPULOUS = 0x083C956A  # the card with 32 KB of memory of its own


class BadFile(ValueError):
    """What is wrong with the file, in words for the player."""


def _looks(bank, turned):
    """How much a card's first bank looks like one (pce_first_bank). turned: its bits have been turned back to try it."""
    at = bank[0x1FFE] | bank[0x1FFF] << 8
    if not 0xE000 <= at < 0xFFF6 or bank[at & 0x1FFF] in (0x00, 0xFF):
        return 0
    return 2 if bank[at & 0x1FFF] in (0x78, 0xD4, 0xD8, 0x4C) else 0 if turned else 1


class Card:
    def __init__(self, data):
        import zlib
        if len(data) > LARGEST + HEADER:
            raise BadFile("This file is larger than any HuCard.")
        data = bytes(data)
        if len(data) % BANK == HEADER:
            data = data[HEADER:]
        straight = _looks(data, False) if len(data) >= BANK else 0
        turned = _looks(data[:BANK].translate(TURN), True) if len(data) >= BANK else 0
        if not straight and not turned:
            raise BadFile("This isn't a TurboGrafx-16 or PC Engine card.")
        if turned > straight:
            data = data.translate(TURN)
        self.used, self.crc = len(data), zlib.crc32(data)
        size = BANK
        while size < len(data):
            size *= 2
        if len(data) in (0x30 * BANK, 0x60 * BANK):  # 384 and 768 KB: two chips, not filled up (see place)
            size = len(data)
        self.bytes = data + bytes(size - len(data))

    def place(self, bank):
        """Where a bank's first byte is, or None if the card's program isn't there. A card with a board of its own for more
        than 1 MB shows the first choice."""
        if bank >= 0x80 or self.crc == POPULOUS and 0x40 <= bank < 0x60:
            return None
        banks = len(self.bytes) // BANK
        if banks == 0x30:  # 384 KB: 256 KB twice, then 128 KB four times
            bank = bank & 0x1F if bank < 0x40 else 0x20 | bank & 0x0F
        elif banks == 0x40 and bank >= 0x40:  # 512 KB: the upper half is seen again
            bank = 0x20 | bank & 0x1F
        elif banks == 0x60 and bank >= 0x40:  # 768 KB: 512 KB, then 256 KB twice
            bank = 0x40 | bank & 0x1F
        return bank * BANK % len(self.bytes)

    def entries(self):
        """Where the processor starts and where interrupts lead, with what is known there (flow.find_code)."""
        found = []
        for vector in (0xFFFE, 0xFFFC, 0xFFFA, 0xFFF8, 0xFFF6):
            at = vector & 0x1FFF
            to = self.bytes[at] | self.bytes[at + 1] << 8
            if to >= 0xE000:
                found.append((-0xE000, to, {7: 0}))
        return found
