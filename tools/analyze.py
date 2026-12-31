# SPDX-License-Identifier: GPL-3.0-or-later
"""Function-boundary analysis for GameCube/Wii programs.

Given a program object (a DOL, a linked-module image or an apploader), this works out where
each function of its code begins and ends, which indirect jumps dispatch through a switch
table (and the cases of each table), and returns the functions in output order.

How it works: BoundaryAnalysis cuts the code by its calls, its ending words and its branches.
CodeFinder (what find_functions runs) adds what that alone gets wrong, each rule measured on
the games whose discs carry a symbol map (docs/finding-code.md):
  - a switch whose table address is kept in a register set far away, in a stack slot, or only
    known by the table itself (recognise_switch_by_value, adopt_orphan_tables);
  - a table found once stays found when a later cut hides how its address was made;
  - a function whose address the code makes (lis/addi: callbacks, threads) is a start, and so is
    one a data word names when it opens a stack frame, whatever word comes before it;
  - a branch to the next function's stack frame is a tail call, not a reason to merge the two;
  - the unreachable blr a compiler leaves after a tail call belongs to that function, and so do
    the nops that align the next one after an rfi;
  - a jump through an unlimited index with no frame open calls one of a list of functions; it
    is no switch.

Library use:  find_functions(program, seeds=(), log=None) -> (analysis, functions)
Command line: python tools/analyze.py <program.dol> [<symbols.sel> | -] [<output.json>]
              [<starts.json>]
The command line writes the function list as one JSON array (default functions.json) and
reports counts on standard error.
"""

import bisect
import json
import os
import struct
import sys

import blood_find   # the same analysis in Blood (falls back to this one)
import blood_run

# Bumped whenever a change can move function bounds, so builds analyse again.
VERSION = 6

# Exact words (blr, bctr, rfi) that may sit right before a code pointer's target.
TERMINATORS = (0x4E800020, 0x4E800420, 0x4C000064)

ADDRESS_SPACE = 1 << 32

BLR = 0x4E800020
BCTR = 0x4E800420
MFLR_R0 = 0x7C0802A6
NOP = 0x60000000
RFI = 0x4C000064
STWUX_R1 = 0x7C21016E    # stwux r1,r1,rX: a frame over 32 KB

# Instruction identities (primary opcode, and extended opcode for groups 19 and 31).
PRIMARY_OPCODE_BRANCH_CONDITIONAL = 16
PRIMARY_OPCODE_BRANCH = 18
PRIMARY_OPCODE_GROUP_19 = 19
PRIMARY_OPCODE_GROUP_31 = 31
PRIMARY_OPCODE_CMPLI = 10
PRIMARY_OPCODE_ADDI = 14
PRIMARY_OPCODE_ADDIS = 15
PRIMARY_OPCODE_ORI = 24
PRIMARY_OPCODE_LWZ = 32
PRIMARY_OPCODE_STW = 36

EXTENDED_OPCODE_BCLR = 16
EXTENDED_OPCODE_BCCTR = 528
EXTENDED_OPCODE_RFI = 50
EXTENDED_OPCODE_MTSPR = 467
EXTENDED_OPCODE_LWZX = 23
EXTENDED_OPCODE_LBZX = 87
EXTENDED_OPCODE_LHZX = 279
EXTENDED_OPCODE_STWX = 151
EXTENDED_OPCODE_OR = 444
EXTENDED_OPCODE_CMP = 0
EXTENDED_OPCODE_CMPL = 32
EXTENDED_OPCODE_ADD = 266
EXTENDED_OPCODE_SUBF = 40
EXTENDED_OPCODE_MULLW = 235

SPR_NUMBER_CTR = 9
BRANCH_ALWAYS_BITS = 0x14

# get-PC idiom: mflr with its register bits cleared, and how far the call may jump.
D_FIELD_MASK = 0x1F << 21
MFLR_WORD_WITHOUT_D_FIELD = 0x7C0802A6
GET_PC_MINIMUM_DISTANCE = 8
GET_PC_MAXIMUM_DISTANCE = 1024

# Switch-table recognition limits.
SWITCH_WINDOW_BYTES = 96
UNCOUNTED_TABLE_ENTRY_LIMIT = 4096
UNCOUNTED_TARGET_SPAN = 0x10000
CONSTANT_SEARCH_DEPTH_LIMIT = 6

# Switch tables worked out by following values (CodeFinder).
JUMP_SEQUENCE_BYTES = 64            # from the bctr back to the mtctr and the table load
SMALLEST_UNCOUNTED_TABLE = 3        # fewer entries prove nothing without a case count
SMALLEST_ORPHAN_RUN = 3
FRAME_WORDS_AFTER_MFLR = 6          # older compilers save lr before they open the frame
CONSTANTS_PER_REGISTER = 8
# Following a value costs one step per word looked at and per constant collected. A jump that needs
# more, or comes after a program's jumps have used up the total, counts as one without a table.
TABLE_STEP_LIMIT = 2000000
PROGRAM_TABLE_STEP_LIMIT = 40000000
VOLATILE_REGISTERS = frozenset([0] + list(range(3, 13)))   # what a call may change

# Words that end the backward constant search with "unknown".
STOPPING_PRIMARY_OPCODES_BY_D_FIELD = frozenset((7, 8, 12, 13, 32, 33, 34, 35, 40, 41, 42, 43))
STOPPING_PRIMARY_OPCODES_BY_A_FIELD = frozenset((20, 21, 23, 25, 26, 27, 28, 29))
STOPPING_GROUP_31_LOADS_BY_D_FIELD = frozenset((EXTENDED_OPCODE_LWZX, EXTENDED_OPCODE_LBZX,
                                                EXTENDED_OPCODE_LHZX))
STOPPING_GROUP_31_ARITHMETIC_BY_D_FIELD = frozenset((EXTENDED_OPCODE_ADD, EXTENDED_OPCODE_SUBF,
                                                     EXTENDED_OPCODE_MULLW))
NEVER_STOPPING_GROUP_31 = frozenset((EXTENDED_OPCODE_STWX, EXTENDED_OPCODE_CMP,
                                     EXTENDED_OPCODE_CMPL))

# Address bases for .sel export sections 1 and 2 (applied to every program).
SYMBOL_SECTION_BASES = {1: 0x80004000, 2: 0x80026C00}

DEFAULT_OUTPUT_PATH = 'functions.json'

# The progress lines.
PROGRESS = {'orphans': 'switch tables told by their entries alone: %d',
            'code': 'function addresses made in code: %d new function starts',
            'pointers': 'code pointers in data: %d new function starts',
            'later': 'later partition: %d functions, %d new split starts'}


# ---- field readers (bit 0 is the most significant bit of the word) ----

def read_primary_opcode(word_value):
    return word_value >> 26


def read_extended_opcode(word_value):
    """Ten-bit extended opcode of group 19/31 words (bits 21-30)."""
    return (word_value >> 1) & 0x3FF


def read_xo_form_extended_opcode(word_value):
    """Nine-bit extended opcode of XO-form words; the OE bit is left out."""
    return (word_value >> 1) & 0x1FF


def read_d_field(word_value):
    return (word_value >> 21) & 0x1F


def read_a_field(word_value):
    return (word_value >> 16) & 0x1F


def read_b_field(word_value):
    return (word_value >> 11) & 0x1F


def sign_extend(displacement, bit_count):
    sign_bit = 1 << (bit_count - 1)
    return (displacement ^ sign_bit) - sign_bit


def read_signed_immediate(word_value):
    return sign_extend(word_value & 0xFFFF, 16)


def read_unsigned_immediate(word_value):
    return word_value & 0xFFFF


def read_link_bit(word_value):
    return word_value & 1


def read_absolute_bit(word_value):
    return (word_value >> 1) & 1


def read_spr_number(word_value):
    """mtspr/mfspr register number; its two five-bit halves are stored swapped."""
    return read_a_field(word_value) | (read_b_field(word_value) << 5)


def branches_always(word_value):
    return (read_d_field(word_value) & BRANCH_ALWAYS_BITS) == BRANCH_ALWAYS_BITS


def compute_branch_target(word_value, word_address):
    """Destination of a primary-16 or primary-18 branch sitting at word_address."""
    if read_primary_opcode(word_value) == PRIMARY_OPCODE_BRANCH:
        displacement = sign_extend(word_value & 0x03FFFFFC, 26)
    else:
        displacement = sign_extend(word_value & 0xFFFC, 16)
    if read_absolute_bit(word_value):
        return displacement % ADDRESS_SPACE
    return (word_address + displacement) % ADDRESS_SPACE


# Group 31 words that write the register in their A field (logic, shifts, sign extensions) and
# those that write none; every other one writes its D field.
GROUP_31_WRITES_A_FIELD = frozenset((24, 26, 28, 60, 124, 284, 316, 412, 444, 476, 536, 792, 824, 922, 954))
GROUP_31_WRITES_NOTHING = frozenset((0, 4, 32, 54, 86, 144, 146, 150, 151, 183, 210, 215, 242, 246, 247, 278, 306,
                                     407, 439, 467, 470, 598, 661, 662, 663, 695, 725, 727, 759, 854, 918, 982,
                                     983, 1014, 535, 567, 599, 631))


def written_register(word_value):
    """The general register a word writes (its result, not an updated address), or None."""
    primary_opcode = word_value >> 26
    if primary_opcode in (7, 8, 12, 13, 14, 15, 32, 33, 34, 35, 40, 41, 42, 43):
        return (word_value >> 21) & 0x1F
    if primary_opcode in (20, 21, 23, 24, 25, 26, 27, 28, 29):
        return (word_value >> 16) & 0x1F
    if primary_opcode == PRIMARY_OPCODE_GROUP_31:
        extended_opcode = (word_value >> 1) & 0x3FF
        if extended_opcode in GROUP_31_WRITES_NOTHING:
            return None
        return (word_value >> (16 if extended_opcode in GROUP_31_WRITES_A_FIELD else 21)) & 0x1F
    return None


# ---- result and bookkeeping objects ----

class StartSet:
    """The ever-growing set of known function starts, with an ordered copy for the
    "next start above an address" question."""

    def __init__(self):
        self.members = set()
        self.ordered_members = []

    def __contains__(self, candidate_start):
        return candidate_start in self.members

    def add(self, new_start):
        if new_start in self.members:
            return
        self.members.add(new_start)
        bisect.insort(self.ordered_members, new_start)

    def add_all(self, new_starts):
        for new_start in new_starts:
            self.add(new_start)

    def next_start_above(self, first_address):
        insertion_position = bisect.bisect_right(self.ordered_members, first_address)
        if insertion_position < len(self.ordered_members):
            return self.ordered_members[insertion_position]
        return None


class AnalysedFunction:
    """One function: [start, end), its switch tables by bctr address, an optional name."""

    def __init__(self, start, end, switch_tables):
        self.start = start
        self.end = end
        self.switch_tables = switch_tables
        self.symbol_name = None

    def to_json(self):
        description = {'start': self.start, 'end': self.end}
        if self.switch_tables:
            description['jt'] = {str(bctr_address): list(self.switch_tables[bctr_address])
                                 for bctr_address in sorted(self.switch_tables)}
        if self.symbol_name:
            description['name'] = self.symbol_name
        return description


# ---- the analysis ----

class BoundaryAnalysis:
    """Holds the program's code words, its get-PC pairs and the start set, and carries out
    partitions. `words` (address -> word) is the one member read by other tools."""

    def __init__(self, program, seeds):
        self.program = program
        self.words = self.build_word_map()
        self.get_pc_target_by_call = {}
        self.get_pc_targets = set()
        self.inline_data = set()
        self.recognise_get_pc_pairs()
        self.start_set = StartSet()
        self.collect_initial_starts(seeds)

    def build_word_map(self):
        word_map = {}
        for text_section in self.program.text:
            for word_index, word_value in enumerate(self.program.words(text_section)):
                word_map[text_section.addr + 4 * word_index] = word_value
        return word_map

    def recognise_get_pc_pairs(self):
        branch_sources_by_target = {}
        for word_address, word_value in self.words.items():
            if read_primary_opcode(word_value) in (PRIMARY_OPCODE_BRANCH,
                                                   PRIMARY_OPCODE_BRANCH_CONDITIONAL):
                target_address = compute_branch_target(word_value, word_address)
                branch_sources_by_target.setdefault(target_address, []).append(word_address)
        candidates = []
        for call_address, word_value in self.words.items():
            if read_primary_opcode(word_value) != PRIMARY_OPCODE_BRANCH or not read_link_bit(word_value):
                continue
            target_address = compute_branch_target(word_value, call_address)
            if not (call_address + GET_PC_MINIMUM_DISTANCE <= target_address
                    <= call_address + GET_PC_MAXIMUM_DISTANCE):
                continue
            landing_word = self.words.get(target_address)
            if landing_word is None or (landing_word & ~D_FIELD_MASK) != MFLR_WORD_WITHOUT_D_FIELD:
                continue
            if read_d_field(landing_word) == 0:
                continue
            candidates.append((call_address, target_address))
        for call_address, target_address in candidates:
            if len(branch_sources_by_target[target_address]) == 1:
                self.add_get_pc_pair(call_address, target_address)
        # a word of one pair's data can read as a branch to another pair's target: it is no branch
        certain_data = frozenset(self.inline_data)
        for call_address, target_address in candidates:
            if (call_address not in self.get_pc_target_by_call and call_address not in certain_data
                    and all(source == call_address or source in certain_data
                            for source in branch_sources_by_target[target_address])):
                self.add_get_pc_pair(call_address, target_address)

    def add_get_pc_pair(self, call_address, target_address):
        self.get_pc_target_by_call[call_address] = target_address
        self.get_pc_targets.add(target_address)
        self.inline_data.update(range(call_address + 4, target_address, 4))

    def collect_initial_starts(self, seeds):
        self.start_set.add(self.program.entry)
        for seed in seeds:
            if seed in self.words and seed not in self.get_pc_targets:
                self.start_set.add(seed)
        for call_address, word_value in self.words.items():
            if read_primary_opcode(word_value) != PRIMARY_OPCODE_BRANCH or not read_link_bit(word_value):
                continue
            if call_address in self.inline_data or call_address in self.get_pc_target_by_call:
                continue
            target_address = compute_branch_target(word_value, call_address)
            if target_address in self.words and target_address != call_address + 4:
                self.start_set.add(target_address)

    # -- partitions --

    def run_partition(self):
        functions = []
        for text_section in self.program.text:
            functions.extend(self.walk_section(text_section))
        return functions

    def walk_section(self, section):
        section_end = section.end
        cursor = section.addr
        while True:
            while cursor < section_end:
                if self.words[cursor] != 0:
                    break
                cursor += 4
            if cursor >= section_end:
                return
            self.start_set.add(cursor)
            analysed_function = self.scan_function_body(cursor, section_end)
            yield analysed_function
            cursor = analysed_function.end

    def scan_function_body(self, first_address, section_end):
        next_start = self.start_set.next_start_above(first_address)
        stop_address = section_end if next_start is None else min(section_end, next_start)
        farthest_forward_target = 0
        switch_tables = {}
        word_address = first_address
        while word_address < stop_address:
            get_pc_target = self.get_pc_target_by_call.get(word_address)
            if get_pc_target is not None and get_pc_target < stop_address:
                word_address = get_pc_target
                continue
            word_value = self.words[word_address]
            if word_value == 0:
                break
            primary_opcode = read_primary_opcode(word_value)
            is_terminator = False
            forward_targets = ()
            if primary_opcode in (PRIMARY_OPCODE_BRANCH, PRIMARY_OPCODE_BRANCH_CONDITIONAL):
                if not read_link_bit(word_value):
                    forward_targets = (compute_branch_target(word_value, word_address),)
                    is_terminator = (primary_opcode == PRIMARY_OPCODE_BRANCH
                                     or branches_always(word_value))
            elif primary_opcode == PRIMARY_OPCODE_GROUP_19:
                extended_opcode = read_extended_opcode(word_value)
                plain_and_always = not read_link_bit(word_value) and branches_always(word_value)
                if extended_opcode == EXTENDED_OPCODE_RFI:
                    is_terminator = True
                elif extended_opcode == EXTENDED_OPCODE_BCLR:
                    is_terminator = plain_and_always
                elif extended_opcode == EXTENDED_OPCODE_BCCTR and plain_and_always:
                    is_terminator = True
                    case_targets = self.find_switch_targets(word_address, first_address)
                    if case_targets:
                        switch_tables[word_address] = case_targets
                        forward_targets = case_targets
            for forward_target in forward_targets:
                if (word_address < forward_target < stop_address
                        and not self.is_tail_call_target(forward_target)):
                    farthest_forward_target = max(farthest_forward_target, forward_target)
            word_address += 4
            if is_terminator and word_address > farthest_forward_target:
                word_address = self.skip_dead_return(word_address, stop_address)
                break
        return AnalysedFunction(first_address, word_address, switch_tables)

    # -- what CodeFinder refines --

    def refine_first_partition(self, functions, report):
        return functions

    def find_switch_targets(self, bctr_address, first_address):
        return self.recognise_switch_table(bctr_address, first_address)

    def is_tail_call_target(self, forward_target):
        return False

    def skip_dead_return(self, end_address, stop_address):
        return end_address

    # -- switch tables --

    def recognise_switch_table(self, bctr_address, first_address):
        """Case targets of the table behind the bctr at bctr_address, or None."""
        window_lowest_address = max(first_address, bctr_address - SWITCH_WINDOW_BYTES)
        recognition_stage = 1
        data_register = None
        table_base_register = None
        provisional_low_half = None
        secondary_register = None
        table_address = None
        case_count = None
        examined_address = bctr_address - 4
        while examined_address >= window_lowest_address:
            word_value = self.words[examined_address]
            primary_opcode = read_primary_opcode(word_value)
            examined_address -= 4
            is_group_31 = primary_opcode == PRIMARY_OPCODE_GROUP_31
            if recognition_stage == 1:
                if (is_group_31 and read_extended_opcode(word_value) == EXTENDED_OPCODE_MTSPR
                        and read_spr_number(word_value) == SPR_NUMBER_CTR):
                    data_register = read_d_field(word_value)
                    recognition_stage = 2
                continue
            if recognition_stage == 2:
                if (is_group_31 and read_extended_opcode(word_value) == EXTENDED_OPCODE_LWZX
                        and read_d_field(word_value) == data_register):
                    table_base_register = read_a_field(word_value)
                    recognition_stage = 3
                continue
            if table_address is None:
                destination = read_d_field(word_value)
                source = read_a_field(word_value)
                if primary_opcode == PRIMARY_OPCODE_ADDI and destination == table_base_register:
                    if source == table_base_register:
                        provisional_low_half = read_signed_immediate(word_value)
                    elif source != 0:
                        provisional_low_half = read_signed_immediate(word_value)
                        secondary_register = source
                elif (primary_opcode == PRIMARY_OPCODE_ADDIS and source == 0
                      and provisional_low_half is not None
                      and destination in (table_base_register, secondary_register)):
                    table_address = (read_signed_immediate(word_value) * 0x10000
                                     + provisional_low_half) % ADDRESS_SPACE
            if case_count is None and primary_opcode == PRIMARY_OPCODE_CMPLI:
                case_count = read_unsigned_immediate(word_value) + 1
            if table_address is not None and case_count is not None:
                break
        if recognition_stage != 3:
            return None
        if table_address is None:
            table_address = self.search_constant_backward(
                table_base_register, bctr_address - 4, first_address, 0, True)
            if table_address is None:
                return None
        if self.program.section_at(table_address) is None:
            return None
        return self.read_table_entries(table_address, case_count, first_address) or None

    def read_table_entries(self, table_address, case_count, first_address):
        entry_limit = UNCOUNTED_TABLE_ENTRY_LIMIT if case_count is None else case_count
        case_targets = []
        for entry_index in range(entry_limit):
            entry_value = self.program.read32(table_address + 4 * entry_index)
            if entry_value is None or entry_value not in self.words:
                break
            if case_count is None and not (first_address <= entry_value
                                           <= first_address + UNCOUNTED_TARGET_SPAN):
                break
            case_targets.append(entry_value)
        return case_targets

    def search_constant_backward(self, target_register, examined_address, first_address,
                                 depth, ignore_lwzx):
        """The constant target_register holds after the word at examined_address runs,
        looking back no further than first_address; None when it cannot be told."""
        if depth > CONSTANT_SEARCH_DEPTH_LIMIT:
            return None
        while examined_address >= first_address:
            word_value = self.words[examined_address]
            primary_opcode = read_primary_opcode(word_value)
            destination = read_d_field(word_value)
            source = read_a_field(word_value)
            earlier_address = examined_address - 4
            examined_address = earlier_address
            if primary_opcode in (PRIMARY_OPCODE_ADDI, PRIMARY_OPCODE_ADDIS) and destination == target_register:
                immediate_value = read_signed_immediate(word_value)
                if primary_opcode == PRIMARY_OPCODE_ADDIS:
                    immediate_value *= 0x10000
                if source == 0:
                    return immediate_value % ADDRESS_SPACE
                nested_value = self.search_constant_backward(
                    source, earlier_address, first_address, depth + 1, False)
                if nested_value is None:
                    return None
                return (nested_value + immediate_value) % ADDRESS_SPACE
            if primary_opcode == PRIMARY_OPCODE_ORI and source == target_register:
                nested_value = self.search_constant_backward(
                    destination, earlier_address, first_address, depth + 1, False)
                if nested_value is None:
                    return None
                return nested_value | read_unsigned_immediate(word_value)
            if primary_opcode == PRIMARY_OPCODE_GROUP_31:
                extended_opcode = read_extended_opcode(word_value)
                if (extended_opcode == EXTENDED_OPCODE_OR and source == target_register
                        and destination == read_b_field(word_value)):
                    return self.search_constant_backward(
                        destination, earlier_address, first_address, depth + 1, False)
                if extended_opcode == EXTENDED_OPCODE_LWZX and ignore_lwzx:
                    continue
                judged_by_d_field_only = (
                    extended_opcode in STOPPING_GROUP_31_LOADS_BY_D_FIELD
                    or read_xo_form_extended_opcode(word_value) in STOPPING_GROUP_31_ARITHMETIC_BY_D_FIELD)
                if judged_by_d_field_only:
                    if destination == target_register:
                        return None
                    continue
                if source == target_register and extended_opcode not in NEVER_STOPPING_GROUP_31:
                    return None
                continue
            if primary_opcode in STOPPING_PRIMARY_OPCODES_BY_D_FIELD and destination == target_register:
                return None
            if primary_opcode in STOPPING_PRIMARY_OPCODES_BY_A_FIELD and source == target_register:
                return None
        return None

    # -- new starts between partitions --

    def qualifies_as_code_pointer(self, candidate_value, first_partition_case_targets):
        if candidate_value % 4 or candidate_value not in self.words:
            return False
        if candidate_value in first_partition_case_targets:
            return False
        preceding_word = self.words.get(candidate_value - 4)
        if preceding_word is None:
            return False
        if preceding_word == 0 or preceding_word in TERMINATORS:
            return True
        return (read_primary_opcode(preceding_word) == PRIMARY_OPCODE_BRANCH
                and not read_link_bit(preceding_word))

    def starts_from_data_pointers(self, functions):
        """New starts named by data words that point just past an ending word."""
        first_partition_case_targets = set()
        for analysed_function in functions:
            for case_targets in analysed_function.switch_tables.values():
                first_partition_case_targets.update(case_targets)
        data_pointer_starts = set()
        for data_section in self.program.data:
            section_bytes = data_section.data
            for byte_offset in range(0, data_section.size - 3, 4):
                word_bytes = section_bytes[byte_offset:byte_offset + 4]
                if len(word_bytes) < 4:
                    raise ValueError('data section holds fewer bytes than its size')
                candidate_value = int.from_bytes(word_bytes, 'big')
                if candidate_value in self.start_set or candidate_value in data_pointer_starts:
                    continue
                if self.qualifies_as_code_pointer(candidate_value, first_partition_case_targets):
                    data_pointer_starts.add(candidate_value)
        return data_pointer_starts

    def locate_function_start(self, function_starts, target_address):
        """First address of the function the binary search lands on, or None."""
        located_position = bisect.bisect_right(function_starts, target_address)
        if located_position == 0:
            return None
        return function_starts[located_position - 1]

    def split_starts(self, functions):
        """Collect branch and case targets that split other functions."""
        function_starts = [analysed_function.start for analysed_function in functions]
        split_start_set = set()
        for examining_function in functions:
            def consider_target(target_address):
                if target_address not in self.words:
                    return
                # (nothing jumps into data the code steps over: the branch is a data word itself)
                if target_address in self.inline_data:
                    return
                if examining_function.start <= target_address < examining_function.end:
                    return
                located_start = self.locate_function_start(function_starts, target_address)
                if located_start is not None and located_start != target_address:
                    split_start_set.add(target_address)

            for word_address in range(examining_function.start, examining_function.end, 4):
                if word_address in self.inline_data:
                    continue
                word_value = self.words[word_address]
                primary_opcode = read_primary_opcode(word_value)
                if primary_opcode in (PRIMARY_OPCODE_BRANCH, PRIMARY_OPCODE_BRANCH_CONDITIONAL):
                    target_address = compute_branch_target(word_value, word_address)
                    if (primary_opcode == PRIMARY_OPCODE_BRANCH and read_link_bit(word_value)
                            and (target_address == word_address + 4
                                 or word_address in self.get_pc_target_by_call)):
                        continue
                    consider_target(target_address)
                for case_target in examining_function.switch_tables.get(word_address, ()):
                    consider_target(case_target)
        return split_start_set


class TooManySteps(Exception):
    """Following the values behind one jump took more than TABLE_STEP_LIMIT steps."""


class CodeFinder(BoundaryAnalysis):
    """BoundaryAnalysis with the refinements the top of this file lists."""

    def __init__(self, program, seeds):
        self.known_tables = {}        # bctr address -> case targets, once recognised
        self.scanned = {}             # (first, stop) -> AnalysedFunction: later cuts redo few
        self.pointer_words = None     # [(address, value)] of the data words naming code
        self.known_constants = {}     # possible_constants' answers, for the jump being looked at
        self.steps_left = 0           # for that jump, and for all that are still to come
        self.program_steps_left = PROGRAM_TABLE_STEP_LIMIT
        self.unfinished_tables = set()   # bctr addresses whose search was stopped by a limit
        super().__init__(program, seeds)
        self.branch_targets = self.collect_branch_targets()

    def collect_branch_targets(self):
        targets = set()
        for word_address, word_value in self.words.items():
            if word_value >> 26 in (PRIMARY_OPCODE_BRANCH, PRIMARY_OPCODE_BRANCH_CONDITIONAL):
                targets.add(compute_branch_target(word_value, word_address))
        return targets

    def refine_first_partition(self, functions, report):
        orphan_count = self.adopt_orphan_tables(functions)
        if orphan_count:
            report(PROGRESS['orphans'] % orphan_count)
            functions = self.run_partition()
        code_constant_starts = self.starts_from_code_constants(functions)
        report(PROGRESS['code'] % len(code_constant_starts))
        self.start_set.add_all(code_constant_starts)
        return functions

    # -- bounds --

    def scan_function_body(self, first_address, section_end):
        next_start = self.start_set.next_start_above(first_address)
        stop_address = section_end if next_start is None else min(section_end, next_start)
        analysed_function = self.scanned.get((first_address, stop_address))
        if analysed_function is None:
            analysed_function = super().scan_function_body(first_address, section_end)
            self.scanned[first_address, stop_address] = analysed_function
        return analysed_function

    def opens_frame(self, address):
        """Whether a function that makes a stack frame starts at address: stwu r1,-N(r1), or
        mflr r0 with that a few words later."""
        first_word = self.words.get(address, 0)
        if first_word >> 16 == 0x9421:
            # (not when lr is saved right before: then the function starts there, and a number
            # like 0x80170000 that happens to name this word is no pointer)
            return bool(first_word & 0x8000) and MFLR_R0 not in (self.words.get(address - 4), self.words.get(address - 8))
        if first_word != MFLR_R0:
            return False
        for later_address in range(address + 4, address + 4 * FRAME_WORDS_AFTER_MFLR, 4):
            later_word = self.words.get(later_address, 0)
            if later_word >> 16 == 0x9421:
                return bool(later_word & 0x8000)
            if later_word >> 26 in (PRIMARY_OPCODE_BRANCH_CONDITIONAL, PRIMARY_OPCODE_BRANCH,
                                    PRIMARY_OPCODE_GROUP_19):
                return False
        return False

    def follows_an_end(self, address):
        preceding_word = self.words.get(address - 4)
        return (preceding_word is not None
                and (preceding_word == 0 or preceding_word in TERMINATORS
                     or (preceding_word >> 26 == PRIMARY_OPCODE_BRANCH and not preceding_word & 1)))

    def is_tail_call_target(self, forward_target):
        return self.follows_an_end(forward_target) and self.opens_frame(forward_target)

    def skip_dead_return(self, end_address, stop_address):
        if (end_address < stop_address and self.words.get(end_address) == BLR
                and self.words.get(end_address - 4) != BLR
                and end_address not in self.branch_targets):
            return end_address + 4
        # nops after an rfi only align the next function (the OS's exception handlers)
        after_nops = end_address
        if self.words.get(end_address - 4) == RFI:
            while (after_nops < stop_address and self.words.get(after_nops) == NOP
                   and after_nops not in self.branch_targets):
                after_nops += 4
        return after_nops if self.words.get(after_nops) else end_address

    # -- switch tables --

    def calls_through_a_list(self, bctr_address, first_address):
        """Whether a bctr leaves the function for good: no frame is open (none was made, or its
        end was just undone) and nothing limited the index. Then the list it loads from holds
        functions, which would otherwise all be taken for cases of one. (Only cmplwi counts as a
        limit: in 157 programs, 6 of the 7 jumps that a signed comparison, one with a register or a
        small mask would have added were such lists.)"""
        for address in range(bctr_address - 4, max(first_address, bctr_address - SWITCH_WINDOW_BYTES) - 4, -4):
            word_value = self.words[address]
            if word_value >> 26 == PRIMARY_OPCODE_CMPLI:
                return False
            if word_value >> 16 == 0x3821:      # addi r1,r1,N
                return True
        return not any(self.words[address] >> 16 == 0x9421 or self.words[address] & 0xFFFF07FF == STWUX_R1
                       for address in range(first_address, bctr_address, 4))

    def find_switch_targets(self, bctr_address, first_address):
        if self.calls_through_a_list(bctr_address, first_address):
            return self.known_tables.get(bctr_address)
        case_targets = (self.recognise_switch_table(bctr_address, first_address)
                        or self.recognise_switch_by_value(bctr_address, first_address))
        if case_targets:
            self.known_tables[bctr_address] = case_targets
            return case_targets
        return self.known_tables.get(bctr_address)

    def jump_sequence(self, bctr_address, first_address):
        """The straight run of words that feeds a bctr, nearest first: [(address, word)]."""
        lowest_address = max(first_address, bctr_address - JUMP_SEQUENCE_BYTES)
        sequence = []
        for address in range(bctr_address - 4, lowest_address - 4, -4):
            word_value = self.words[address]
            primary_opcode = word_value >> 26
            if primary_opcode in (PRIMARY_OPCODE_BRANCH, PRIMARY_OPCODE_GROUP_19):
                break
            if primary_opcode == PRIMARY_OPCODE_BRANCH_CONDITIONAL and (word_value & 1 or branches_always(word_value)):
                break
            sequence.append((address, word_value))
        return sequence

    def table_load(self, bctr_address, first_address):
        """How the bctr's target is loaded: (address of the load, registers one of which holds
        the table, constant added to it), or None when it is no indexed load."""
        sequence = self.jump_sequence(bctr_address, first_address)
        wanted = None
        for position, (address, word_value) in enumerate(sequence):
            primary_opcode = word_value >> 26
            if wanted is None:
                if (primary_opcode == PRIMARY_OPCODE_GROUP_31 and read_extended_opcode(word_value) == EXTENDED_OPCODE_MTSPR
                        and read_spr_number(word_value) == SPR_NUMBER_CTR):
                    wanted = read_d_field(word_value)
                continue
            if (primary_opcode == PRIMARY_OPCODE_GROUP_31 and read_extended_opcode(word_value) == EXTENDED_OPCODE_LWZX
                    and read_d_field(word_value) == wanted):
                return address, (read_a_field(word_value), read_b_field(word_value)), 0
            if primary_opcode == PRIMARY_OPCODE_LWZ and read_d_field(word_value) == wanted:
                pointer_register, displacement = read_a_field(word_value), read_signed_immediate(word_value)
                for earlier_address, earlier_word in sequence[position + 1:]:
                    if (earlier_word >> 26 == PRIMARY_OPCODE_GROUP_31
                            and read_xo_form_extended_opcode(earlier_word) == EXTENDED_OPCODE_ADD
                            and read_d_field(earlier_word) == pointer_register):
                        return (earlier_address, (read_a_field(earlier_word), read_b_field(earlier_word)),
                                displacement)
                    if written_register(earlier_word) == pointer_register:
                        return None
                return None
            if written_register(word_value) == wanted:
                return None
        return None

    def recognise_switch_by_value(self, bctr_address, first_address):
        """The case targets of a bctr whose table address is found by following the values of
        the registers its load adds up; None when no value gives a table of this function, or
        when following them takes too long (what was found up to there is not used)."""
        load = self.table_load(bctr_address, first_address)
        if load is None or bctr_address in self.unfinished_tables:
            return None
        allowed = self.steps_left = min(TABLE_STEP_LIMIT, self.program_steps_left)
        self.known_constants = {}
        try:
            return self.follow_values_to_table(load, bctr_address, first_address)
        except TooManySteps:
            self.unfinished_tables.add(bctr_address)
            return None
        finally:
            self.program_steps_left -= allowed - max(self.steps_left, 0)
            self.known_constants = {}

    def spend_steps(self, count):
        self.steps_left -= count
        if self.steps_left < 0:
            raise TooManySteps

    def follow_values_to_table(self, load, bctr_address, first_address):
        load_address, base_registers, displacement = load
        case_count = None
        for address in range(load_address - 4, max(first_address, bctr_address - SWITCH_WINDOW_BYTES) - 4, -4):
            if self.words[address] >> 26 == PRIMARY_OPCODE_CMPLI:
                case_count = read_unsigned_immediate(self.words[address]) + 1
                break
        for base_register in base_registers:
            for constant in sorted(self.possible_constants(base_register, load_address, first_address)):
                case_targets = self.checked_table((constant + displacement) % ADDRESS_SPACE, case_count, first_address)
                if case_targets:
                    return case_targets
        return None

    def checked_table(self, table_address, case_count, first_address):
        """The targets of a table at table_address if every entry is a place in this function."""
        if table_address % 4 or self.program.section_at(table_address) is None:
            return None
        if case_count is not None and case_count > UNCOUNTED_TABLE_ENTRY_LIMIT:
            case_count = None
        case_targets = []
        for entry_index in range(UNCOUNTED_TABLE_ENTRY_LIMIT if case_count is None else case_count):
            entry_value = self.program.read32(table_address + 4 * entry_index)
            if (entry_value is None or entry_value not in self.words
                    or not first_address < entry_value <= first_address + UNCOUNTED_TARGET_SPAN):
                if case_count is not None:
                    self.spend_steps(entry_index + 1)
                    return None
                break
            case_targets.append(entry_value)
        self.spend_steps(len(case_targets) + 1)
        if len(case_targets) < (2 if case_count is not None else SMALLEST_UNCOUNTED_TABLE):
            return None
        return case_targets

    def possible_constants(self, register, before_address, first_address, depth=0):
        """The constants `register` may hold just before before_address: from the nearest word
        above that writes it, or, when that one can't be told, from every word of the function
        so far that does. The caller checks each against the table it would name.

        One answer serves every later question with the same arguments: code that keeps a
        variable on the stack loads and stores its slot again and again, and each load asks for
        all the stores."""
        if depth > CONSTANT_SEARCH_DEPTH_LIMIT:
            return frozenset()
        question = register, before_address, first_address, depth
        constants = self.known_constants.get(question)
        if constants is None:
            constants = frozenset(self.find_constants(register, before_address, first_address, depth))
            self.known_constants[question] = constants
        self.spend_steps(len(constants) + 1)
        return constants

    def find_constants(self, register, before_address, first_address, depth):
        nearest = True
        constants = set()
        crossed_call = False
        for address in range(before_address - 4, first_address - 4, -4):
            self.spend_steps(1)
            word_value = self.words[address]
            if word_value >> 26 == PRIMARY_OPCODE_BRANCH and word_value & 1:
                crossed_call = True
            if written_register(word_value) != register:
                continue
            if nearest and crossed_call and register in VOLATILE_REGISTERS:
                return set()   # (a call came between: whatever it was is gone)
            constants |= self.constants_written(word_value, address, first_address, depth)
            if (nearest and constants) or len(constants) >= CONSTANTS_PER_REGISTER:
                break
            nearest = False
            if register in VOLATILE_REGISTERS:
                break
        return constants

    def constants_written(self, word_value, address, first_address, depth):
        """What the word at address may put in the register it writes, when that is constant."""
        primary_opcode = word_value >> 26
        source = read_a_field(word_value)
        if primary_opcode in (PRIMARY_OPCODE_ADDI, PRIMARY_OPCODE_ADDIS):
            immediate = read_signed_immediate(word_value) * (0x10000 if primary_opcode == PRIMARY_OPCODE_ADDIS else 1)
            if source == 0:
                return {immediate % ADDRESS_SPACE}
            return {(constant + immediate) % ADDRESS_SPACE
                    for constant in self.possible_constants(source, address, first_address, depth + 1)}
        if primary_opcode == PRIMARY_OPCODE_ORI:
            return {constant | read_unsigned_immediate(word_value)
                    for constant in self.possible_constants(read_d_field(word_value), address, first_address, depth + 1)}
        if (primary_opcode == PRIMARY_OPCODE_GROUP_31 and read_extended_opcode(word_value) == EXTENDED_OPCODE_OR
                and read_d_field(word_value) == read_b_field(word_value)):
            return self.possible_constants(read_d_field(word_value), address, first_address, depth + 1)
        if primary_opcode == PRIMARY_OPCODE_LWZ and source == 1:
            # a value the compiler ran out of registers for: whatever the function stored there
            constants = set()
            self.spend_steps((address - first_address) // 4)
            for store_address in range(first_address, address, 4):
                store_word = self.words[store_address]
                if (store_word >> 26 == PRIMARY_OPCODE_STW and store_word & 0x1FFFFF == word_value & 0x1FFFFF):
                    constants |= self.possible_constants(read_d_field(store_word), store_address, first_address, depth + 1)
            return constants
        return set()

    def collect_pointer_words(self):
        if self.pointer_words is None:
            self.pointer_words = []
            for data_section in self.program.data:
                word_count = min(data_section.size, len(data_section.data)) // 4
                for word_index, value in enumerate(struct.unpack_from('>%dI' % word_count, data_section.data)):
                    if value in self.words:
                        self.pointer_words.append((data_section.addr + 4 * word_index, value))
        return self.pointer_words

    def adopt_orphan_tables(self, functions):
        """For each function with an indexed jump nobody could read: the runs of data words that
        all name places inside that function are its tables. Their targets become the cases of
        those jumps (one jump may get another's cases too: a case nobody takes costs a label).
        Returns how many jumps got a table."""
        waiting = {}
        for analysed_function in functions:
            for address in range(analysed_function.start, analysed_function.end, 4):
                if (self.words[address] == BCTR and address not in analysed_function.switch_tables
                        and self.table_load(address, analysed_function.start) is not None):
                    waiting.setdefault(analysed_function.start, (analysed_function, []))[1].append(address)
        if not waiting:
            return 0
        first_addresses = sorted(waiting)
        claimed = set()
        for case_targets in self.known_tables.values():
            claimed.update(case_targets)
        found = {}
        run, run_owner, previous_address = [], None, None

        def close_run():
            if run_owner is not None and len(run) >= SMALLEST_ORPHAN_RUN and not claimed.issuperset(run):
                found.setdefault(run_owner, []).extend(run)

        for pointer_address, value in self.collect_pointer_words():
            position = bisect.bisect_left(first_addresses, value) - 1
            owner = first_addresses[position] if position >= 0 else None
            if owner is not None and (value >= waiting[owner][0].end or value % 4 or self.opens_frame(value)):
                owner = None
            if owner != run_owner or previous_address is None or pointer_address != previous_address + 4:
                close_run()
                run, run_owner = [], owner
            run.append(value)
            previous_address = pointer_address
        close_run()
        adopted = 0
        for first_address, case_targets in found.items():
            for bctr_address in waiting[first_address][1]:
                self.known_tables[bctr_address] = sorted(set(case_targets))
                adopted += 1
        if adopted:
            self.scanned.clear()
        return adopted

    # -- new starts between partitions --

    def qualifies_as_code_pointer(self, candidate_value, first_partition_case_targets):
        if super().qualifies_as_code_pointer(candidate_value, first_partition_case_targets):
            return True
        # a function after one that never returns (it ends with a call: exit, a throw)
        return (candidate_value % 4 == 0 and candidate_value not in first_partition_case_targets
                and self.opens_frame(candidate_value))

    def starts_from_code_constants(self, functions):
        """New starts whose address the code makes with lis and addi/ori: callbacks, thread
        entries, handlers. Only a place that opens a frame counts, or an empty function: a number
        that looks like an address (0x80100000) names some other word, often one after a jump."""
        case_targets = set()
        for targets in self.known_tables.values():
            case_targets.update(targets)
        code_constant_starts = set()
        for analysed_function in functions:
            high_halves = {}
            for address in range(analysed_function.start, analysed_function.end, 4):
                word_value = self.words[address]
                primary_opcode = word_value >> 26
                if primary_opcode == PRIMARY_OPCODE_ADDIS and read_a_field(word_value) == 0:
                    high_halves[read_d_field(word_value)] = (word_value & 0xFFFF) << 16
                    continue
                if primary_opcode == PRIMARY_OPCODE_ADDI:
                    high_half = high_halves.get(read_a_field(word_value))
                    value = None if high_half is None else (high_half + read_signed_immediate(word_value)) % ADDRESS_SPACE
                elif primary_opcode == PRIMARY_OPCODE_ORI:
                    high_half = high_halves.get(read_d_field(word_value))
                    value = None if high_half is None else high_half | word_value & 0xFFFF
                else:
                    value = None
                if (value is not None and value in self.words and value not in self.start_set
                        and (self.words[value] == BLR or self.opens_frame(value))
                        and self.qualifies_as_code_pointer(value, case_targets)
                        and not analysed_function.start < value < analysed_function.end):
                    code_constant_starts.add(value)
                register = written_register(word_value)
                if register is not None:
                    high_halves.pop(register, None)
        return code_constant_starts


def report_unfinished_tables(analysis, functions, log):
    """Says which jumps have no table because looking for it was stopped by a limit. (Also when
    the caller wants no progress lines: a build's log then has it from standard error.)"""
    unfinished = getattr(analysis, 'unfinished_tables', None)
    if not unfinished:
        return
    for analysed_function in functions:
        unfinished = unfinished.difference(analysed_function.switch_tables)
    log_unfinished(sorted(unfinished), log)


def log_unfinished(listed, log):
    if listed:
        log('switch tables not looked for to the end, treated as not found (too many values to follow): %d, at %s%s'
            % (len(listed), ' '.join('%08X' % address for address in listed[:20]), ' ...' if len(listed) > 20 else ''))


def functions_of(dol, seeds=(), log=None):
    """find_functions' list of functions, from the Blood program when it can be used (tools/blood_find.py)."""
    seeds = list(seeds)
    if sum(section.size for section in dol.text) < blood_find.SMALLEST or blood_run.program() is None:
        return find_functions(dol, seeds, log)[1]
    lines, unfinished = [], []

    def report(kind, *numbers):
        lines.append(PROGRESS[kind] % numbers)

    functions = blood_find.find(dol, seeds, AnalysedFunction, report, unfinished.extend)
    if functions is None:
        return find_functions(dol, seeds, log)[1]
    log_unfinished(unfinished, lines.append if log else print_to_standard_error)
    if blood_run.checking():
        reference_lines = []
        reference = find_functions(dol, seeds, reference_lines.append)[1]
        if [f.to_json() for f in reference] != [f.to_json() for f in functions] or log and reference_lines != lines:
            raise SystemExit('tools/analyze.py: Blood and Python find different functions (RECOMP_BLOOD=check)')
    for line in lines if log else ():
        log(line)
    return functions


def find_functions(dol, seeds=(), log=None, analysis_class=CodeFinder):
    """Analyse the program `dol`; return (analysis object, list of functions in output order).
    Extra first addresses come from `seeds`; `log`, when given, receives progress lines.
    analysis_class: BoundaryAnalysis cuts by the plain rules alone (its tests use that)."""

    def report(message):
        if log:
            log(message)

    analysis = analysis_class(dol, seeds)
    functions = analysis.refine_first_partition(analysis.run_partition(), report)
    data_pointer_starts = analysis.starts_from_data_pointers(functions)
    report(PROGRESS['pointers'] % len(data_pointer_starts))
    analysis.start_set.add_all(data_pointer_starts)
    while True:
        functions = analysis.run_partition()
        split_start_set = analysis.split_starts(functions)
        split_start_set.difference_update(analysis.start_set.members)
        report(PROGRESS['later'] % (len(functions), len(split_start_set)))
        if not split_start_set:
            report_unfinished_tables(analysis, functions, log or print_to_standard_error)
            return analysis, functions
        analysis.start_set.add_all(split_start_set)


# ---- command line ----

def read_symbol_map(symbol_path):
    """Address -> name for the .sel exports of sections 1 and 2 (later rows win)."""
    from sel import parse_sel
    symbol_file_sections, exports = parse_sel(symbol_path)
    symbol_map = {}
    for symbol_name, symbol_value, symbol_section_index in exports:
        symbol_base = SYMBOL_SECTION_BASES.get(symbol_section_index)
        if symbol_base is not None:
            symbol_map[symbol_base + symbol_value] = symbol_name
    return symbol_map


def read_extra_starts(extra_starts_path, program):
    """Numbers from the starts file that fall inside a text section; [] when it is absent."""
    if not os.path.exists(extra_starts_path):
        return []
    with open(extra_starts_path) as extra_starts_file:
        extra_start_values = json.load(extra_starts_file)
    return [extra_start for extra_start in extra_start_values
            if any(text_section.addr <= extra_start < text_section.addr + text_section.size
                   for text_section in program.text)]


def attach_symbol_names(functions, symbol_map):
    for analysed_function in functions:
        if analysed_function.start in symbol_map:
            analysed_function.symbol_name = symbol_map[analysed_function.start]


def print_to_standard_error(message):
    print(message, file=sys.stderr)


def run_command_line(arguments):
    from dol import Dol
    if not arguments:
        raise SystemExit('usage: analyze.py <program.dol> [<symbols.sel> | -] [<output.json>] '
                         '[<starts.json>]')
    program_path = arguments[0]
    symbol_path = arguments[1] if len(arguments) > 1 else '-'
    output_path = arguments[2] if len(arguments) > 2 else DEFAULT_OUTPUT_PATH
    program = Dol(program_path)
    symbol_map = {} if symbol_path == '-' else read_symbol_map(symbol_path)
    seeds = list(symbol_map)
    if len(arguments) > 3:
        seeds.extend(read_extra_starts(arguments[3], program))
    functions = functions_of(program, seeds, print_to_standard_error)
    attach_symbol_names(functions, symbol_map)
    table_total = sum(len(analysed_function.switch_tables) for analysed_function in functions)
    output_objects = [analysed_function.to_json() for analysed_function in functions]
    print_to_standard_error('%d functions, %d switch tables' % (len(functions), table_total))
    with open(output_path, 'w') as output_file:
        json.dump(output_objects, output_file)


if __name__ == '__main__':
    run_command_line(sys.argv[1:])
