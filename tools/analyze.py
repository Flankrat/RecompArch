# SPDX-License-Identifier: GPL-2.0-only
"""Function-boundary analysis for GameCube/Wii programs.

Given a program object (a DOL, a linked-module image or an apploader), this works out where
each function of its code begins and ends, which indirect jumps dispatch through a switch
table (and the cases of each table), and returns the functions in output order.

Library use:  find_functions(program, seeds=(), log=None) -> (analysis, functions)
Command line: python tools/analyze.py <program.dol> [<symbols.sel> | -] [<output.json>]
              [<starts.json>]
The command line writes the function list as one JSON array (default functions.json) and
reports counts on standard error.
"""

import bisect
import json
import os
import sys

# Bumped whenever a change can move function bounds, so builds analyse again.
VERSION = 4

# Exact words (blr, bctr, rfi) that may sit right before a code pointer's target.
TERMINATORS = (0x4E800020, 0x4E800420, 0x4C000064)

ADDRESS_SPACE = 1 << 32

# Instruction identities (primary opcode, and extended opcode for groups 19 and 31).
PRIMARY_OPCODE_BRANCH_CONDITIONAL = 16
PRIMARY_OPCODE_BRANCH = 18
PRIMARY_OPCODE_GROUP_19 = 19
PRIMARY_OPCODE_GROUP_31 = 31
PRIMARY_OPCODE_CMPLI = 10
PRIMARY_OPCODE_ADDI = 14
PRIMARY_OPCODE_ADDIS = 15
PRIMARY_OPCODE_ORI = 24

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
        branch_count_by_target = {}
        for word_address, word_value in self.words.items():
            if read_primary_opcode(word_value) in (PRIMARY_OPCODE_BRANCH,
                                                   PRIMARY_OPCODE_BRANCH_CONDITIONAL):
                target_address = compute_branch_target(word_value, word_address)
                branch_count_by_target[target_address] = branch_count_by_target.get(target_address, 0) + 1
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
            if read_d_field(landing_word) == 0 or branch_count_by_target.get(target_address) != 1:
                continue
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
                if cursor + 4 > section_end:
                    raise ValueError('text section at %08X ends in a partial word' % section.addr)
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
            if word_address + 4 > section_end:
                raise ValueError('text section ending at %08X has a partial last word' % section_end)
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
                    case_targets = self.recognise_switch_table(word_address, first_address)
                    if case_targets:
                        switch_tables[word_address] = case_targets
                        forward_targets = case_targets
            for forward_target in forward_targets:
                if word_address < forward_target < stop_address:
                    farthest_forward_target = max(farthest_forward_target, forward_target)
            word_address += 4
            if is_terminator and word_address > farthest_forward_target:
                break
        return AnalysedFunction(first_address, word_address, switch_tables)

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
                if destination == target_register and (
                        extended_opcode in STOPPING_GROUP_31_LOADS_BY_D_FIELD
                        or read_xo_form_extended_opcode(word_value) in STOPPING_GROUP_31_ARITHMETIC_BY_D_FIELD):
                    return None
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
                candidate_value = int.from_bytes(section_bytes[byte_offset:byte_offset + 4], 'big')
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
        """Branch and case targets that fall inside some other function, not at its start."""
        function_starts = [analysed_function.start for analysed_function in functions]
        split_start_set = set()
        for examining_function in functions:
            def consider_target(target_address):
                if target_address not in self.words:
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


def find_functions(dol, seeds=(), log=None):
    """Analyse the program `dol`; return (analysis object, list of functions in output order).
    Extra first addresses come from `seeds`; `log`, when given, receives progress lines."""

    def report(message):
        if log:
            log(message)

    analysis = BoundaryAnalysis(dol, seeds)
    functions = analysis.run_partition()
    data_pointer_starts = analysis.starts_from_data_pointers(functions)
    report('code pointers in data: %d new function starts' % len(data_pointer_starts))
    analysis.start_set.add_all(data_pointer_starts)
    partition_number = 1
    while True:
        partition_number += 1
        functions = analysis.run_partition()
        split_start_set = analysis.split_starts(functions)
        split_start_set.difference_update(analysis.start_set.members)
        report('partition %d: %d functions, %d new split starts'
               % (partition_number, len(functions), len(split_start_set)))
        if not split_start_set:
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
    analysis, functions = find_functions(program, seeds, print_to_standard_error)
    attach_symbol_names(functions, symbol_map)
    table_total = sum(len(analysed_function.switch_tables) for analysed_function in functions)
    with open(output_path, 'w') as output_file:
        json.dump([analysed_function.to_json() for analysed_function in functions], output_file)
    print_to_standard_error('%d functions, %d switch tables' % (len(functions), table_total))


if __name__ == '__main__':
    run_command_line(sys.argv[1:])
