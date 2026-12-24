/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Ending and restarting the program, the page for the next program, and a developer's texts.
 * DESIGN.md says why it is built this way; "R..." are the rules of NOTE.md. */
#include "xk_group4.h"

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

/* Interrupt code must never meet a lock hidden in an atomic. */
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2, "needs atomics without locks");

/* ---- Numbers in the console's memory: little-endian, at any address ---- */

static uint32_t get16(const uint8_t *from)
{
    return (uint32_t)from[0] | (uint32_t)from[1] << 8;
}

static uint32_t get32(const uint8_t *from)
{
    return get16(from) | get16(from + 2) << 16;
}

static void put32(uint8_t *to, uint32_t value)
{
    to[0] = (uint8_t)(value & 0xFFu);
    to[1] = (uint8_t)(value >> 8 & 0xFFu);
    to[2] = (uint8_t)(value >> 16 & 0xFFu);
    to[3] = (uint8_t)(value >> 24);
}

/* ---- The log: each kind of line once, then only counted (R43) ---- */

enum {
    LINE_FORMAT_MISSING,
    LINE_RECORD_MISSING,
    LINE_LIST_FULL,
    LINE_TOO_LATE,
    LINE_CALL_MISSING,
    LINE_CALL_NO_FUNCTION,
    LINE_ROUTINE,
    LINE_BUG_CHECK,
    LINE_PAGE_MISSING,
    LINE_POINTER_MISSING,
    LINE_NO_NEW_PAGE,
    LINE_KINDS
};

static const char *const line_names[LINE_KINDS] = {
    "DbgPrint: no memory at Format",
    "HalRegisterShutdownNotification: no memory at Record",
    "HalRegisterShutdownNotification: no room for another record",
    "HalRegisterShutdownNotification: the end has begun, record not taken in",
    "end of the program: record without memory skipped",
    "end of the program: record without a function skipped",
    "HalReturnToFirmware: unknown Routine",
    "KeBugCheck",
    "quick restart: no memory where LaunchDataPage points",
    "LaunchDataPage: no memory for the export itself",
    "LaunchDataPage: no memory for the kept page"
};

static _Atomic uint64_t line_counts[LINE_KINDS];

/* Counts the line; 1 if it is the first of its kind and has to be written. */
static int line_is_new(int kind)
{
    return atomic_fetch_add(&line_counts[kind], 1) == 0;
}

void xk_group4_note_counts(void)
{
    for (int kind = 0; kind < LINE_KINDS; kind++) {
        uint64_t count = atomic_load(&line_counts[kind]);
        if (count > 1)
            xk_note("%s: %llu times in all", line_names[kind], (unsigned long long)count);
    }
}

/* ---- The list of records (R1 to R7), see DESIGN.md section 1 ---- */

#define LIST_PLACES 64u  /* records at once (R6) */
#define END_SHEETS 2u    /* sheets 0 and 1: only for the thread that ends the program */
#define SHEETS 34u       /* with 32 for everybody */

#define HEAD_SHEET 0xFFu      /* list_head: which sheet counts */
#define HEAD_END_BEGUN 0x100u /* list_head: nothing new comes in any more (R7) */
#define HEAD_VERSION 0x200u   /* list_head: added with each change */

typedef struct Record {
    uint32_t address;
    uint32_t priority; /* the bits of a number with a sign */
} Record;

typedef struct List { /* a thread's own copy */
    uint32_t count;
    Record record[LIST_PLACES];
} List;

typedef struct Sheet {
    _Atomic uint32_t claimed; /* not used for the first END_SHEETS */
    _Atomic uint32_t count;
    _Atomic uint64_t record[LIST_PLACES]; /* address in the lower half, priority in the upper */
} Sheet;

static Sheet sheets[SHEETS];
static _Atomic uint64_t list_head; /* 0: sheet 0, which is empty */
static _Atomic uint32_t end_owner; /* the thread that ends the program, 0: none yet */

enum Change { TAKE_IN, TAKE_OUT, TAKE_FIRST };
enum Outcome { CHANGED, NOTHING_THERE, LIST_FULL, TOO_LATE };

/* A copy of the list as it was at one instant, and the head that belongs to it. */
static uint64_t copy_list(List *list)
{
    for (;;) {
        uint64_t head = atomic_load(&list_head);
        Sheet *sheet = &sheets[head & HEAD_SHEET];
        list->count = atomic_load(&sheet->count);
        for (uint32_t i = 0; i < list->count; i++) {
            uint64_t both = atomic_load(&sheet->record[i]);
            list->record[i].address = (uint32_t)(both & 0xFFFFFFFFu);
            list->record[i].priority = (uint32_t)(both >> 32);
        }
        if (atomic_load(&list_head) == head)
            return head;
    }
}

static void fill_sheet(Sheet *sheet, const List *list)
{
    for (uint32_t i = 0; i < list->count; i++)
        atomic_store(&sheet->record[i],
                     (uint64_t)list->record[i].priority << 32 | list->record[i].address);
    atomic_store(&sheet->count, list->count);
}

static uint32_t claim_sheet(void)
{
    for (uint32_t i = END_SHEETS;; i = i + 1 < SHEETS ? i + 1 : END_SHEETS) {
        if (atomic_load(&sheets[i].claimed) == 0 && atomic_exchange(&sheets[i].claimed, 1) == 0)
            return i;
    }
}

static void give_back_sheet(uint32_t sheet)
{
    if (sheet >= END_SHEETS)
        atomic_store(&sheets[sheet].claimed, 0);
}

static void remove_at(List *list, uint32_t place)
{
    list->count--;
    for (uint32_t i = place; i < list->count; i++)
        list->record[i] = list->record[i + 1];
}

static int remove_address(List *list, uint32_t address)
{
    for (uint32_t i = 0; i < list->count; i++) {
        if (list->record[i].address == address) {
            remove_at(list, i);
            return 1;
        }
    }
    return 0;
}

/* Orders priorities as numbers with a sign without converting them to one. */
static uint32_t rank(uint32_t priority)
{
    return priority ^ 0x80000000u;
}

/* Behind all records of the same or a higher priority (R9, R10). There must be room. */
static void insert(List *list, Record record)
{
    uint32_t place = list->count++;
    while (place > 0 && rank(list->record[place - 1].priority) < rank(record.priority)) {
        list->record[place] = list->record[place - 1];
        place--;
    }
    list->record[place] = record;
}

/* One change of the list, in one step for everybody else. TAKE_FIRST writes the address to *record. */
static enum Outcome change_list(enum Change change, Record *record)
{
    uint32_t owner = atomic_load(&end_owner);
    int ends = owner != 0 && owner == xk_this_thread();
    uint32_t claimed = 0; /* 0: none, sheet 0 is never claimed */
    enum Outcome outcome;
    List list;

    for (;;) {
        uint64_t head = copy_list(&list);
        uint32_t old_sheet = (uint32_t)(head & HEAD_SHEET);
        uint32_t new_sheet;
        uint64_t new_head;

        if (change == TAKE_FIRST) {
            outcome = NOTHING_THERE;
            if (list.count == 0)
                break;
            *record = list.record[0];
            remove_at(&list, 0);
        } else if (change == TAKE_OUT) {
            outcome = NOTHING_THERE;
            if (!remove_address(&list, record->address))
                break;
        } else {
            outcome = TOO_LATE;
            if (head & HEAD_END_BEGUN)
                break;
            outcome = LIST_FULL;
            if (!remove_address(&list, record->address) && list.count == LIST_PLACES)
                break;
            insert(&list, *record);
        }

        if (ends) {
            new_sheet = old_sheet == 0 ? 1 : 0;
        } else {
            if (claimed == 0)
                claimed = claim_sheet();
            new_sheet = claimed;
        }
        fill_sheet(&sheets[new_sheet], &list);
        new_head = ((head & ~(uint64_t)HEAD_SHEET) | new_sheet) + HEAD_VERSION;
        if (atomic_compare_exchange_strong(&list_head, &head, new_head)) {
            give_back_sheet(old_sheet);
            return CHANGED;
        }
    }
    give_back_sheet(claimed);
    return outcome;
}

static void hal_register_shutdown_notification(XkCall *call)
{
    Record record = { call->arg[0], 0 };
    const uint8_t *memory;

    if ((call->arg[1] & 0xFFu) == 0) {
        (void)change_list(TAKE_OUT, &record);
        return;
    }
    memory = xk_mem(record.address, 8);
    if (memory == NULL) {
        if (line_is_new(LINE_RECORD_MISSING))
            xk_note("%s 0x%08X", line_names[LINE_RECORD_MISSING], (unsigned)record.address);
        return;
    }
    record.priority = get32(memory + 4);
    switch (change_list(TAKE_IN, &record)) {
    case LIST_FULL:
        if (line_is_new(LINE_LIST_FULL))
            xk_note("%s, there are %u", line_names[LINE_LIST_FULL], LIST_PLACES);
        break;
    case TOO_LATE:
        if (line_is_new(LINE_TOO_LATE))
            xk_note("%s", line_names[LINE_TOO_LATE]);
        break;
    case CHANGED:
    case NOTHING_THERE:
        break;
    }
}

/* ---- LaunchDataPage (section 5 of the note) ---- */

#define PAGE_BYTES 4096u
#define PATH_AT 8u
#define PATH_BYTES 520u

static _Atomic uint32_t launch_export; /* where the console keeps LaunchDataPage; never its value */
static uint8_t page_copy[PAGE_BYTES];  /* used by `fill`, later by the thread that ends the program */
static char path_copy[PATH_BYTES + 1];

static void fill_launch_data_page(uint32_t address)
{
    uint32_t page = 0;
    uint8_t *memory;

    atomic_store(&launch_export, address);
    if (xk_launch_kept(page_copy)) {
        page = xk_launch_new_page();
        memory = page != 0 ? xk_mem(page, PAGE_BYTES) : NULL;
        if (memory != NULL) {
            memcpy(memory, page_copy, PAGE_BYTES);
        } else {
            page = 0;
            if (line_is_new(LINE_NO_NEW_PAGE))
                xk_note("%s", line_names[LINE_NO_NEW_PAGE]);
        }
    }
    memory = xk_mem(address, 4);
    if (memory != NULL)
        put32(memory, page);
    else if (line_is_new(LINE_POINTER_MISSING))
        xk_note("%s", line_names[LINE_POINTER_MISSING]);
}

/* The length of the path up to its last semicolon, or else its last backslash (R25). */
static uint32_t folder_length(const char *path)
{
    const char *end = strrchr(path, ';');
    if (end == NULL)
        end = strrchr(path, '\\');
    return end != NULL ? (uint32_t)(end - path) : 0;
}

/* Finishes the description of a quick restart: what the page asks for (R24 to R27). */
static void read_launch_page(XkEnd *end)
{
    uint32_t export_address = atomic_load(&launch_export);
    uint32_t page;
    const uint8_t *memory;

    if (export_address == 0)
        return;
    memory = xk_mem(export_address, 4);
    if (memory == NULL) {
        if (line_is_new(LINE_POINTER_MISSING))
            xk_note("%s", line_names[LINE_POINTER_MISSING]);
        return;
    }
    page = get32(memory);
    if (page == 0)
        return;
    memory = xk_mem(page, PAGE_BYTES);
    if (memory == NULL) {
        if (line_is_new(LINE_PAGE_MISSING))
            xk_note("%s (0x%08X)", line_names[LINE_PAGE_MISSING], (unsigned)page);
        return;
    }
    memcpy(page_copy, memory, PAGE_BYTES);
    memcpy(path_copy, page_copy + PATH_AT, PATH_BYTES);
    path_copy[PATH_BYTES] = '\0';

    end->page = page_copy;
    end->page_kind = get32(page_copy);
    end->page_program = get32(page_copy + 4);
    end->path = path_copy;
    end->folder_length = folder_length(path_copy);
    if (end->page_kind == 1)
        end->kind = XK_END_MENU;
    else if (path_copy[0] != '\0')
        end->kind = XK_END_LAUNCH;
}

/* ---- The end (sections 3 and 4 of the note) ---- */

/* Written and read only by the thread that is `end_owner`. */
static XkEnd the_end;
static int end_reads_page;

/* Calls what is in the list until it is empty (R9 to R13). Nothing is held during a call. */
static void call_the_list(void)
{
    Record record;

    while (change_list(TAKE_FIRST, &record) == CHANGED) {
        const uint8_t *memory = xk_mem(record.address, 4);
        uint32_t function;

        if (memory == NULL) {
            if (line_is_new(LINE_CALL_MISSING))
                xk_note("%s (0x%08X)", line_names[LINE_CALL_MISSING], (unsigned)record.address);
            continue;
        }
        function = get32(memory);
        if (function == 0) {
            if (line_is_new(LINE_CALL_NO_FUNCTION))
                xk_note("%s (0x%08X)", line_names[LINE_CALL_NO_FUNCTION], (unsigned)record.address);
            continue;
        }
        xk_call_game(function, record.address);
    }
}

/* in_order: with `xk_ending` and the list (R8). reads_page: a quick restart. */
static _Noreturn void end_program(uint32_t kind, uint32_t code, int in_order, int reads_page)
{
    uint32_t me = xk_this_thread();
    uint32_t owner = 0;

    if (atomic_compare_exchange_strong(&end_owner, &owner, me)) {
        the_end = (XkEnd){ .kind = kind, .code = code, .path = "" };
        end_reads_page = reads_page;
        if (!in_order)
            xk_end(&the_end);
        atomic_fetch_or(&list_head, HEAD_END_BEGUN);
        xk_ending(kind);
    } else if (owner != me) {
        xk_wait_for_end(); /* R14 */
    }
    /* A function of the list that ends the program itself goes on from here, too (R15). */
    call_the_list();
    if (end_reads_page)
        read_launch_page(&the_end);
    xk_end(&the_end);
}

static _Noreturn void hal_return_to_firmware(XkCall *call)
{
    uint32_t routine = call->arg[0];

    switch (routine) {
    case 0:
        end_program(XK_END_HALT, routine, 0, 0);
    case 2:
        end_program(XK_END_RESTART, routine, 1, 1);
    case 4:
        end_program(XK_END_FAULT, routine, 0, 0);
    default:
        if (routine != 1 && routine != 3 && line_is_new(LINE_ROUTINE))
            xk_note("%s %u, taken as a restart", line_names[LINE_ROUTINE], (unsigned)routine);
        end_program(XK_END_RESTART, routine, 1, 0);
    }
}

static _Noreturn void hal_initiate_shutdown(XkCall *call)
{
    (void)call;
    end_program(XK_END_POWER_OFF, 0, 1, 0);
}

#define FAULT_PLACES 16u

/* One description for each thread: the program may keep it, so not on the stack while there is room. */
static XkEnd fault_ends[FAULT_PLACES];
static _Atomic uint32_t fault_ends_used;

/* Looks at nothing that another thread could hold up (R18). */
static _Noreturn void ke_bug_check(XkCall *call)
{
    XkEnd here;
    uint32_t place = atomic_load(&fault_ends_used);
    XkEnd *end = &here;

    while (place < FAULT_PLACES && !atomic_compare_exchange_weak(&fault_ends_used, &place, place + 1)) {
    }
    if (place < FAULT_PLACES)
        end = &fault_ends[place];
    *end = (XkEnd){ .kind = XK_END_FAULT, .code = call->arg[0], .path = "" };
    if (line_is_new(LINE_BUG_CHECK))
        xk_note("%s: the program stopped itself, code 0x%08X", line_names[LINE_BUG_CHECK],
                (unsigned)call->arg[0]);
    xk_end(end);
}

/* ---- DbgPrint (section 6 of the note) ---- */

#define TEXT_MOST 512u    /* characters that one call brings out (R31) */
#define FORMAT_MOST 4096u /* R41 */

typedef struct Output {
    uint32_t used;
    uint8_t text[TEXT_MOST];
} Output;

typedef struct Arguments {
    uint64_t next; /* address of the next one; may run past the end of the 32 bits */
} Arguments;

enum Size { SIZE_PLAIN, SIZE_HH, SIZE_H, SIZE_L, SIZE_W, SIZE_64 };

typedef struct Part {
    int left, plus, blank, zero, prefix; /* flags */
    int has_precision;
    uint32_t width;
    uint32_t precision;
    enum Size size;
    uint8_t type;
} Part;

static void put_byte(Output *output, uint8_t byte)
{
    if (output->used < TEXT_MOST)
        output->text[output->used++] = byte;
}

static void put_bytes(Output *output, const uint8_t *bytes, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
        put_byte(output, bytes[i]);
}

static void put_repeated(Output *output, char character, uint32_t count)
{
    while (count-- > 0)
        put_byte(output, (uint8_t)character);
}

/* The next 4 bytes of arguments; 0 where there is no memory (R42). */
static uint32_t take32(Arguments *arguments)
{
    const uint8_t *memory = NULL;

    if (arguments->next <= 0xFFFFFFFFu)
        memory = xk_mem((uint32_t)arguments->next, 4);
    arguments->next += 4;
    return memory != NULL ? get32(memory) : 0;
}

static uint64_t take64(Arguments *arguments)
{
    uint64_t low = take32(arguments);
    return low | (uint64_t)take32(arguments) << 32;
}

/* Reads a whole number in Format from *at on. Above TEXT_MOST it counts as TEXT_MOST (R41). */
static uint32_t read_number(const uint8_t *format, uint32_t length, uint32_t *at)
{
    uint32_t value = 0;

    for (; *at < length; ++*at) {
        uint8_t character = format[*at];
        if (character < '0' || character > '9')
            break;
        value = value * 10 + (uint32_t)(character - '0');
        if (value > TEXT_MOST)
            value = TEXT_MOST;
    }
    return value;
}

/* The byte at `at`, or 0 behind the end of Format, which no piece of a part begins with. */
static uint8_t peek(const uint8_t *format, uint32_t length, uint32_t at)
{
    return at < length ? format[at] : 0;
}

static enum Size read_size(const uint8_t *format, uint32_t length, uint32_t *at)
{
    uint8_t first = peek(format, length, *at);
    uint8_t second = peek(format, length, *at + 1);

    switch (first) {
    case 'h':
        *at += second == 'h' ? 2 : 1;
        return second == 'h' ? SIZE_HH : SIZE_H;
    case 'l':
        *at += second == 'l' ? 2 : 1;
        return second == 'l' ? SIZE_64 : SIZE_L;
    case 'w':
        *at += 1;
        return SIZE_W;
    case 'j':
        *at += 1;
        return SIZE_64;
    case 'I':
        if (second == '6' && peek(format, length, *at + 2) == '4') {
            *at += 3;
            return SIZE_64;
        }
        *at += second == '3' && peek(format, length, *at + 2) == '2' ? 3 : 1;
        return SIZE_PLAIN;
    case 'z':
    case 't':
    case 'L':
        *at += 1;
        return SIZE_PLAIN;
    default:
        return SIZE_PLAIN;
    }
}

/* Reads a part; *at stands behind its '%' and is moved behind the part. 0 if Format ends before the type. */
static int read_part(const uint8_t *format, uint32_t length, uint32_t *at, Part *part, Arguments *arguments)
{
    memset(part, 0, sizeof *part);
    for (;; ++*at) {
        uint8_t flag = peek(format, length, *at);
        if (flag == '-')
            part->left = 1;
        else if (flag == '+')
            part->plus = 1;
        else if (flag == ' ')
            part->blank = 1;
        else if (flag == '0')
            part->zero = 1;
        else if (flag == '#')
            part->prefix = 1;
        else
            break;
    }

    if (peek(format, length, *at) == '*') {
        uint32_t width = take32(arguments);
        ++*at;
        if (width & 0x80000000u) {
            part->left = 1;
            width = 0u - width;
        }
        part->width = width < TEXT_MOST ? width : TEXT_MOST;
    } else {
        part->width = read_number(format, length, at);
    }

    if (peek(format, length, *at) == '.') {
        ++*at;
        part->has_precision = 1;
        if (peek(format, length, *at) == '*') {
            uint32_t precision = take32(arguments);
            ++*at;
            if (precision & 0x80000000u)
                part->has_precision = 0;
            else
                part->precision = precision < TEXT_MOST ? precision : TEXT_MOST;
        } else {
            part->precision = read_number(format, length, at);
        }
    }

    part->size = read_size(format, length, at);
    if (*at >= length)
        return 0;
    part->type = format[(*at)++];
    return 1;
}

/* A number: sign, prefix, zeros, digits, filled up to the width. `sign` is 0 for none. */
static void put_number(Output *output, const Part *part, uint64_t value, uint32_t base, int capitals, char sign)
{
    const char *digits = capitals ? "0123456789ABCDEF" : "0123456789abcdef";
    uint8_t reversed[22]; /* 64 bits in octal */
    uint32_t count = 0;
    uint32_t least = part->has_precision ? part->precision : 1;
    uint32_t zeros;
    uint32_t body;
    uint32_t fill;
    int hexadecimal_prefix = part->prefix && base == 16 && value != 0;
    int octal_prefix = part->prefix && base == 8; /* the first digit is a 0, also for the number 0 */

    for (; value != 0; value /= base)
        reversed[count++] = (uint8_t)digits[value % base];
    zeros = least > count ? least - count : 0;
    if (octal_prefix && zeros == 0)
        zeros = 1;
    body = (sign != 0 ? 1u : 0u) + (hexadecimal_prefix ? 2u : 0u) + zeros + count;
    fill = part->width > body ? part->width - body : 0;
    if (part->zero && !part->left && !part->has_precision) {
        zeros += fill;
        fill = 0;
    }

    if (!part->left)
        put_repeated(output, ' ', fill);
    if (sign != 0)
        put_byte(output, (uint8_t)sign);
    if (hexadecimal_prefix) {
        put_byte(output, '0');
        put_byte(output, capitals ? 'X' : 'x');
    }
    put_repeated(output, '0', zeros);
    while (count > 0)
        put_byte(output, reversed[--count]);
    if (part->left)
        put_repeated(output, ' ', fill);
}

static void put_signed(Output *output, const Part *part, Arguments *arguments)
{
    uint64_t value;
    uint64_t sign_bit;
    char sign = 0;

    if (part->size == SIZE_64) {
        value = take64(arguments);
        sign_bit = (uint64_t)1 << 63;
    } else {
        value = take32(arguments);
        sign_bit = part->size == SIZE_HH ? 0x80u : part->size == SIZE_H ? 0x8000u : 0x80000000u;
        value &= sign_bit | (sign_bit - 1);
    }
    if (value & sign_bit) {
        value = (0u - value) & (sign_bit | (sign_bit - 1));
        sign = '-';
    } else if (part->plus) {
        sign = '+';
    } else if (part->blank) {
        sign = ' ';
    }
    put_number(output, part, value, 10, 0, sign);
}

static void put_unsigned(Output *output, const Part *part, Arguments *arguments)
{
    uint32_t base = part->type == 'u' ? 10 : part->type == 'o' ? 8 : 16;
    uint64_t value;

    if (part->size == SIZE_64)
        value = take64(arguments);
    else
        value = take32(arguments);
    if (part->size == SIZE_HH)
        value &= 0xFFu;
    else if (part->size == SIZE_H)
        value &= 0xFFFFu;
    put_number(output, part, value, base, part->type == 'X', 0);
}

/* Characters filled up to the width. */
static void put_text(Output *output, const Part *part, const uint8_t *text, uint32_t count)
{
    uint32_t fill = part->width > count ? part->width - count : 0;

    if (!part->left)
        put_repeated(output, part->zero ? '0' : ' ', fill);
    put_bytes(output, text, count);
    if (part->left)
        put_repeated(output, ' ', fill);
}

/* 1 if the part's characters have 16 bits: the size says so, or without one the type. */
static int is_wide(const Part *part, int by_type)
{
    if (part->size == SIZE_L || part->size == SIZE_W)
        return 1;
    if (part->size == SIZE_H || part->size == SIZE_HH)
        return 0;
    return by_type;
}

static uint8_t narrowed(uint32_t character)
{
    return character >= 1 && character <= 255 ? (uint8_t)character : (uint8_t)'?'; /* R40 */
}

static void put_character(Output *output, const Part *part, Arguments *arguments)
{
    uint32_t value = take32(arguments);
    Part shape = *part;
    uint8_t character;
    uint32_t count = 1;

    if (is_wide(part, part->type == 'C')) {
        character = narrowed(value & 0xFFFFu);
    } else {
        character = (uint8_t)(value & 0xFFu);
        if (character == 0) { /* left out, but it has taken up its place in the width (R40) */
            count = 0;
            if (shape.width > 0)
                shape.width--;
        }
    }
    put_text(output, &shape, &character, count);
}

/* The characters behind a part of type s, S or Z, brought to `text`. How many, or one of these: */
#define TEXT_NULL 0xFFFFFFFFu
#define TEXT_NO_MEMORY 0xFFFFFFFEu

/* `most` characters of 8 bits, up to a zero byte if `ends_at_zero`. */
static uint32_t fetch_narrow(uint32_t address, uint32_t most, int ends_at_zero, uint8_t *text)
{
    uint32_t count = most;
    const uint8_t *memory;

    if (most == 0)
        return 0;
    if (ends_at_zero) {
        count = xk_cstr_len(address, most);
        if (count == 0)
            return xk_mem(address, 1) != NULL ? 0 : TEXT_NO_MEMORY;
        if (count > most)
            count = most;
    }
    memory = xk_mem(address, count);
    if (memory == NULL)
        return TEXT_NO_MEMORY;
    memcpy(text, memory, count);
    return count;
}

/* The same with characters of 16 bits. If the memory ends on the way, so does the text (R36). */
static uint32_t fetch_wide(uint32_t address, uint32_t most, int ends_at_zero, uint8_t *text)
{
    uint32_t count = 0;

    for (; count < most; count++) {
        uint64_t at = (uint64_t)address + 2 * (uint64_t)count;
        const uint8_t *memory = at <= 0xFFFFFFFFu ? xk_mem((uint32_t)at, 2) : NULL;
        uint32_t character;

        if (memory == NULL)
            return count > 0 ? count : TEXT_NO_MEMORY;
        character = get16(memory);
        if (character == 0 && ends_at_zero)
            break;
        text[count] = narrowed(character);
    }
    return count;
}

static uint32_t fetch_text(const Part *part, uint32_t address, uint32_t most, uint8_t *text)
{
    int wide = is_wide(part, part->type == 'S');

    if (address == 0)
        return TEXT_NULL;
    if (part->type == 'Z') {
        const uint8_t *counted = xk_mem(address, 8);
        uint32_t length;
        if (counted == NULL)
            return TEXT_NO_MEMORY;
        length = wide ? get16(counted) / 2 : get16(counted);
        address = get32(counted + 4);
        if (address == 0)
            return TEXT_NULL;
        if (length < most)
            most = length;
    }
    return wide ? fetch_wide(address, most, part->type != 'Z', text)
                : fetch_narrow(address, most, part->type != 'Z', text);
}

static void put_string(Output *output, const Part *part, Arguments *arguments)
{
    uint8_t text[TEXT_MOST];
    uint32_t most = part->has_precision ? part->precision : TEXT_MOST;
    uint32_t count = fetch_text(part, take32(arguments), most, text);

    if (count == TEXT_NULL || count == TEXT_NO_MEMORY) {
        const char *instead = count == TEXT_NULL ? "(null)" : "(no memory)";
        count = (uint32_t)strlen(instead);
        memcpy(text, instead, count);
        if (count > most)
            count = most;
    }
    put_text(output, part, text, count);
}

static void put_pointer(Output *output, const Part *part, Arguments *arguments)
{
    uint32_t value = take32(arguments);
    uint8_t digits[8];

    for (int i = 7; i >= 0; i--) {
        digits[i] = (uint8_t)"0123456789ABCDEF"[value & 15u];
        value >>= 4;
    }
    put_text(output, part, digits, 8);
}

static void build_text(Output *output, const uint8_t *format, uint32_t length, Arguments *arguments)
{
    uint32_t at = 0;

    while (at < length && output->used < TEXT_MOST) {
        uint32_t start = at;
        uint8_t character = format[at++];
        Part part;

        if (character != '%') {
            put_byte(output, character);
            continue;
        }
        if (!read_part(format, length, &at, &part, arguments)) {
            put_bytes(output, format + start, at - start); /* R39 */
            continue;
        }
        switch (part.type) {
        case 'd':
        case 'i':
            put_signed(output, &part, arguments);
            break;
        case 'u':
        case 'o':
        case 'x':
        case 'X':
            put_unsigned(output, &part, arguments);
            break;
        case 'c':
        case 'C':
            put_character(output, &part, arguments);
            break;
        case 's':
        case 'S':
        case 'Z':
            put_string(output, &part, arguments);
            break;
        case 'p':
            put_pointer(output, &part, arguments);
            break;
        case '%':
            put_byte(output, '%');
            break;
        case 'n': /* R38 */
            arguments->next += 4;
            break;
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G':
        case 'a':
        case 'A': /* R37 */
            arguments->next += 8;
            put_bytes(output, format + start, at - start);
            break;
        default: /* R39 */
            put_bytes(output, format + start, at - start);
            break;
        }
    }
}

static void dbg_print(XkCall *call)
{
    uint32_t address = call->arg[0];
    Arguments arguments = { call->arg[1] };
    const uint8_t *format;
    uint32_t length;
    Output output;

    call->ret = 0;
    if (!xk_debug_text_wanted())
        return;
    length = xk_cstr_len(address, FORMAT_MOST);
    if (length > FORMAT_MOST)
        length = FORMAT_MOST;
    format = xk_mem(address, length > 0 ? length : 1);
    if (format == NULL) {
        if (line_is_new(LINE_FORMAT_MISSING))
            xk_note("%s 0x%08X", line_names[LINE_FORMAT_MISSING], (unsigned)address);
        return;
    }
    output.used = 0;
    build_text(&output, format, length, &arguments);
    xk_debug_text((const char *)output.text, output.used);
}

/* ---- The table ---- */

const XkEntry xk_group4[] = {
    { 8, 0, "DbgPrint", dbg_print },
    { 47, 8, "HalRegisterShutdownNotification", hal_register_shutdown_notification },
    { 49, 4, "HalReturnToFirmware", hal_return_to_firmware },
    { 95, 4, "KeBugCheck", ke_bug_check },
    { 360, 0, "HalInitiateShutdown", hal_initiate_shutdown }
};
const unsigned xk_group4_count = sizeof xk_group4 / sizeof xk_group4[0];

const XkData xk_group4_data[] = {
    { 164, 4, "LaunchDataPage", fill_launch_data_page }
};
const unsigned xk_group4_data_count = sizeof xk_group4_data / sizeof xk_group4_data[0];
