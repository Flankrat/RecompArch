// SPDX-License-Identifier: GPL-3.0-or-later
// Every system function the other test programs don't use, at least once, with what is right and what isn't.
#include "ps3.h"

#define FUNCTION(library, name, id, ...) s64 name(__VA_ARGS__); WISH(library, name, id)
FUNCTION(sys_fs, fs_write, 0xecdcf2ab, s32, const void*, u64, u64*);
FUNCTION(sys_fs, fs_seek, 0xa397d042, s32, s64, s32, u64*);
FUNCTION(sys_fs, fs_stat, 0x7de6dced, const char*, void*);
FUNCTION(sys_fs, fs_fstat, 0xef3efa34, s32, void*);
FUNCTION(sys_fs, fs_chmod, 0x99406d0b, const char*, s32);
FUNCTION(sys_fs, fs_mkdir, 0xba901fe6, const char*, s32);
FUNCTION(sys_fs, fs_rmdir, 0x2796fdf3, const char*);
FUNCTION(sys_fs, fs_unlink, 0x7f4677a8, const char*);
FUNCTION(sys_fs, fs_opendir, 0x3f61245c, const char*, s32*);
FUNCTION(sys_fs, fs_closedir, 0xff42dcc3, s32);
FUNCTION(sys_fs, fs_readdir, 0x5c74903d, s32, void*, u64*);
FUNCTION(sysPrxForUser, shared_new, 0xb257540b, u32 size, u64 flags, u32* id);
FUNCTION(sysPrxForUser, shared_free, 0x409ad939, u32 id);
FUNCTION(sysPrxForUser, shared_map, 0xdc578057, u32 address, u32 id, u64 flags);
FUNCTION(sysPrxForUser, shared_unmap, 0x4643ba6e, u32 address, u32* id);
FUNCTION(sysPrxForUser, lwcond_destroy, 0x1c9a942c, void*);
FUNCTION(sysPrxForUser, lwcond_signal_all, 0xe9a1bd84, void*);
FUNCTION(sysPrxForUser, spin_new, 0x8c2bb498, u32*);
FUNCTION(sysPrxForUser, spin_lock, 0xa285139d, u32*);
FUNCTION(sysPrxForUser, spin_try, 0x722a0254, u32*);
FUNCTION(sysPrxForUser, spin_unlock, 0x5267cb35, u32*);
FUNCTION(cellGcmSys, gcm_report, 0x9a0159af, u32);
FUNCTION(cellGcmSys, gcm_map_at, 0x63441cb4, u32 address, u32 offset, u32 size);
FUNCTION(cellGcmSys, gcm_table, 0x2922aed0, u32*);
FUNCTION(cellGcmSys, gcm_display, 0x0e6b0dae, void);
FUNCTION(cellGcmSys, gcm_mode, 0x4ae8d215, u32);
FUNCTION(cellGcmSys, gcm_set_status, 0xa47c09ff, void);
FUNCTION(cellGcmSys, gcm_prepare, 0x0b4b62d5, u32, u32);
FUNCTION(cellGcmSys, gcm_at_once, 0xacee8542, u32);
FUNCTION(cellGcmSys, gcm_last, 0x63387071, void);
FUNCTION(cellGcmSys, gcm_beats, 0x723bbc7e, void);
FUNCTION(cellGcmSys, gcm_current, 0x93806525, u8*);
FUNCTION(cellGcmSys, gcm_tile1, 0xd0b1d189, void);
FUNCTION(cellGcmSys, gcm_tile2, 0xbd100dbc, void);
FUNCTION(cellGcmSys, gcm_tile3, 0x4524cccd, void);
FUNCTION(cellGcmSys, gcm_tile4, 0xd9b7653e, void);
FUNCTION(cellGcmSys, gcm_cull, 0xa75640e8, void);
FUNCTION(cellSysutil, video_configuration, 0x15b0b0cd, u32, void*, void*);
FUNCTION(cellSysutil, video_state, 0x887572d5, u32, u32, void*);
FUNCTION(cellSysutil, util_unregister, 0x02ff3c1b, s32);
FUNCTION(cellSysmodule, module_start, 0x63ff6ff9, void);
FUNCTION(cellSysmodule, module_end, 0x96c07adf, void);
FUNCTION(sys_io, pad_clear, 0x0d5f2c14, u32);
FUNCTION(sys_io, pad_info, 0x3aaad464, void*);
FUNCTION(sys_io, pad_can_do, 0xdbf4c59c, u32, u32*);
FUNCTION(sys_io, pad_data_extra, 0x6bc09c61, u32, u32*, void*);
FUNCTION(sys_io, pad_pressure, 0xf83f8182, u32, u32);
FUNCTION(sys_io, pad_sensors, 0xbe5be3ba, u32, u32);
FUNCTION(sys_io, pad_has_pressure, 0x0e2dfaad, u32);
FUNCTION(sys_io, pad_has_sensors, 0x78200559, u32);
FUNCTION(sys_io, kb_init, 0x433f6ec0, u32);
FUNCTION(sys_io, kb_end, 0xbfce3285, void);
FUNCTION(sys_io, kb_read, 0xff0a21b7, u32, void*);
FUNCTION(sys_io, kb_mode, 0xdeefdfa7, u32, u32);
FUNCTION(sys_io, kb_code, 0xa5f85e4d, u32, u32);
FUNCTION(sys_io, kb_letter, 0x4ab1fa77, u32, u32, u32, u32);
FUNCTION(sys_io, kb_lights, 0x3f72c56e, u32, u32);
FUNCTION(sys_io, kb_info, 0x2f1774d5, void*);
FUNCTION(sys_io, kb_config, 0x1f71ecbe, u32, void*);
FUNCTION(sys_io, kb_clear, 0x2073b7f6, u32);
// sys_net only here, so the other programs' lists of libraries stay as they were
LIBRARY(sys_net);
FUNCTION(sys_net, net_start, 0x139a9e9b, void*);
FUNCTION(sys_net, net_finish, 0xb68d5625, void);
FUNCTION(sys_net, net_errno_at, 0x6005cde1, void);
FUNCTION(sys_net, net_h_errno_at, 0xc9157d30, void);
FUNCTION(sys_net, net_host_by_name, 0x71f4c717, const char*);
FUNCTION(sys_net, net_host_by_address, 0xf7ac8941, const void*, u32, s32);
FUNCTION(sys_net, net_socket, 0x9c056962, s32, s32, s32);
FUNCTION(sys_net, net_connect, 0x64f66d35, s32, const void*, u32);
FUNCTION(sys_net, net_send, 0xdc751b40, s32, const void*, u64, s32);
FUNCTION(sys_net, net_receive, 0xfba04f37, s32, void*, u64, s32);
FUNCTION(sys_net, net_send_to, 0x9647570b, s32, const void*, u64, s32, const void*, u32);
FUNCTION(sys_net, net_receive_from, 0x1f953b9f, s32, void*, u64, s32, void*, u32*);
FUNCTION(sys_net, net_poll, 0x051ee3ee, void*, u32, s32);
FUNCTION(sys_net, net_close, 0x6db6e8cd, s32);
FUNCTION(sys_net, net_shutdown, 0xa50777c6, s32, s32);
FUNCTION(sys_net, net_set_option, 0x88f03575, s32, s32, s32, const void*, u32);
FUNCTION(sys_net, net_get_option, 0x5a045bd1, s32, s32, s32, void*, u32*);
FUNCTION(sys_net, net_bind, 0xb0a59804, s32, const void*, u32);

static const struct { u32 protocol, recursive, shared, adaptive; u64 key; s32 flags; u32 pad; char name[8]; } plain = { 2, 0x20, 0x200, 0x2000, 0, 0, 0, "m" };
static const struct { u32 shared; s32 flags; u64 key; char name[8]; } cond_attributes = { 0x200, 0, 0, "c" };
static const struct { u32 protocol, shared; u64 key; s32 flags; u32 pad; char name[8]; } sem_attributes = { 1, 0x200, 0, 0, 0, "s" };
static const struct { u32 protocol; s32 type; char name[8]; } queue_attributes = { 1, 1, "q" };
static const struct { u32 protocol, recursive; char name[8]; } light_attributes = { 1, 0x20, "l" };

static void memory(void)
{
    u32 before[2], after[2], id, other, start, at, twice;
    call(352, before);
    say_number("memory a program has", before[0]);
    say_hex("address space", call(330, 0x20000000, 0x40F, 0, &start));
    say_hex("too odd", call(330, 0x1000000, 0x40F, 0, &at));
    say_number("aligned", start % 0x10000000);
    say_hex("memory", (u32)shared_new(0x300000, 0x400, &id));
    say_hex("odd size", (u32)shared_new(0x310000, 0x400, &other));
    say_hex("in small pages", (u32)shared_new(0x30000, 0x200, &other));
    call(352, after);
    say_number("taken", before[1] - after[1]);
    say_hex("put there", (u32)shared_map(start + 0x100000, id, 0x40000));
    say_hex("again", (u32)shared_map(start, id, 0x40000));
    say_hex("on top of it", (u32)shared_map(start + 0x200000, other, 0x40000));
    say_hex("outside", (u32)shared_map(start + 0x20000000, other, 0x40000));
    say_hex("over the end", (u32)shared_map(start + 0x1FFF0000, other, 0x40000));
    say_hex("wherever there is room", call(337, start, other, 0x40000, &at));
    say_number("found", at - start);
    *(u32*)(u64)at = 3;
    *(u32*)(u64)(start + 0x100000 + 0x2FFFFC) = 4;
    say_number("holds", *(u32*)(u64)at + *(u32*)(u64)(start + 0x3FFFFC));
    say_hex("free while in use", (u32)shared_free(id));
    say_hex("space while in use", call(331, start));
    say_hex("taken away", (u32)shared_unmap(start + 0x100000, &twice));
    say_number("the same", twice == id);
    say_hex("nothing there", (u32)shared_unmap(start + 0x100000, &twice));
    say_hex("freed", (u32)shared_free(id));
    say_hex("no such memory", (u32)shared_free(id));
    shared_unmap(at, &twice);
    shared_free(other);
    say_hex("space given back", call(331, start));
    say_hex("twice", call(331, start));
    call(352, after);
    say_number("all back", before[1] == after[1]);
}

static u32 mutex, cond, sem;
static volatile u32 where, woken;
static u32 light_cond[2], spin;
static u64 light[3];
static void waits(u64 bit)
{
    call(102, mutex, 0);
    where |= (u32)bit;
    if (!call(107, cond, 0)) woken |= (u32)bit;
    call(104, mutex);
}
static void light_waits(u64 bit)
{
    lw_lock(light, 0);
    where |= (u32)bit;
    if (!lwcond_wait(light_cond, 0)) woken |= (u32)bit;
    lw_unlock(light);
}
static void spins(u64 n)
{
    while (n--)
    {
        spin_lock(&spin);
        const u32 v = woken;
        if (n % 100 == 0) call(141, 50); // the other one tries meanwhile
        woken = v + 1;
        spin_unlock(&spin);
    }
}
static void ends_at_once(u64 v) { thread_exit(v); }
static char order[16];
static volatile u32 done;
static void names_itself(u64 letter)
{
    call(92, sem, 0);
    order[done++] = (char)letter;
}

static void threads(void)
{
    call(100, &mutex, &plain);
    call(105, &cond, mutex, &cond_attributes);
    say_hex("free", call(103, mutex));
    say_hex("ours already", call(103, mutex));
    call(104, mutex);
    say_hex("in use by a condition", call(101, mutex));
    u64 a = start_thread(waits, 1, 900), b = start_thread(waits, 2, 950), d = start_thread(waits, 4, 1100);
    call(141, 1000);
    say_number("waiting", where);
    say_hex("waited for", call(106, cond));
    say_hex("nobody of that name", call(110, cond, 12345));
    say_hex("this one", call(110, cond, d));
    join(d);
    say_number("woken", woken);
    call(108, cond);
    join(a);
    say_number("woken", woken);
    call(109, cond);
    join(b);
    say_number("woken", woken);
    say_hex("condition gone", call(106, cond));
    say_hex("mutex gone", call(101, mutex));
    say_hex("really", call(101, mutex));

    lw_create(light, &light_attributes);
    lwcond_create(light_cond, light, 0);
    say_hex("light and free", (u32)lw_trylock(light));
    say_hex("not twice", (u32)lw_lock(light, 0));
    lw_unlock(light);
    where = woken = 0;
    a = start_thread(light_waits, 1, 900);
    b = start_thread(light_waits, 2, 900);
    call(141, 1000);
    say_hex("waited for", (u32)lwcond_destroy(light_cond));
    say_hex("all", (u32)lwcond_signal_all(light_cond));
    join(a);
    join(b);
    say_number("woken", woken);
    say_hex("light condition gone", (u32)lwcond_destroy(light_cond));
    say_hex("light one gone", (u32)lw_destroy(light));

    woken = 0;
    spin_new(&spin);
    a = start_thread(spins, 2000, 900);
    b = start_thread(spins, 2000, 1100);
    join(a);
    join(b);
    say_number("spun", woken);
    where = 0;
    for (u32 k = 0; k < 2500; k++) where += (u32)join(start_thread(ends_at_once, k, 900)); // more than there is room for at once
    say_number("one after the other", where);
    say_hex("free", (u32)spin_try(&spin));
    say_hex("taken", (u32)spin_try(&spin));

    // a thread that waits already gets its place when its priority changes
    static const struct { u32 protocol, shared; u64 key; s32 flags; u32 pad; char name[8]; } by_priority = { 2, 0x200, 0, 0, 0, "p" };
    s32 v = 5;
    call(90, &sem, &sem_attributes, 2, 7);
    call(114, sem, &v);
    say_number("semaphore holds", (u64)v);
    call(91, sem);
    call(90, &sem, &by_priority, 0, 7);
    a = start_thread(names_itself, 'a', 900);
    b = start_thread(names_itself, 'b', 901);
    d = start_thread(names_itself, 'c', 902);
    call(141, 1000);
    say_hex("later", call(47, a, 2000));
    call(48, a, &v);
    say_number("now", (u64)v);
    say_hex("too large", call(47, a, 4000));
    say_hex("nobody", call(47, 99999, 1000));
    for (u32 k = 0; k < 3; k++) call(94, sem, 1), call(141, 1000);
    join(a);
    join(b);
    join(d);
    say(order);
    say("\n");

    say_hex("name", call(56, 1, "another"));
    s32 joinable = 9;
    call(46, &joinable);
    say_number("the first one can be joined", (u64)joinable);
    u32 stack[2];
    call(49, stack);
    const u32 here = (u32)(u64)&stack;
    say_number("on its stack", here >= stack[0] && here < stack[0] + stack[1] && stack[1] >= 0x10000);
    call(94, sem, 1);
    a = start_thread(names_itself, 'x', 900);
    say_hex("left alone", call(45, a));
    say_hex("not twice", call(45, a));
    call(141, 1000);
    say_hex("gone", call(44, a, 0));
    call(43);
    say_number("process", call(1));

    u64 s0, n0, s1, n1;
    call(145, &s0, &n0);
    call(141, 1500000);
    call(145, &s1, &n1);
    const u64 took = (s1 - s0) * 1000000000 + n1 - n0;
    say(took >= 1500000000 && took < 1501000000 ? "a second and a half\n" : "wrong time\n");
}

static void events(void)
{
    u32 queue, port, other;
    call(128, &queue, &queue_attributes, 0x1234, 4);
    say_hex("same key", call(128, &other, &queue_attributes, 0x1234, 4));
    call(134, &port, 3, 7);
    say_hex("no such key", call(140, port, 0x9999));
    say_hex("by key", call(140, port, 0x1234));
    say_hex("connected already", call(136, port, queue));
    for (u32 k = 0; k < 4; k++) call(138, port, k, 0, 0);
    say_hex("full", call(138, port, 4, 0, 0));
    say_hex("emptied", call(133, queue));
    call(138, port, 77, 0, 0);
    say_number("then", call_all(130, queue, 0, 1000, 0, 0, 0).r5);
    say_hex("in vain", (u32)call_all(130, queue, 0, 1000, 0, 0, 0).r3);
    say_hex("still connected", call(135, port));
    say_hex("cut", call(137, port));
    say_hex("no use", call(138, port, 0, 0, 0));
    say_hex("port gone", call(135, port));
    say_hex("queue gone", call(129, queue, 0));
    say_hex("really", call(129, queue, 0));
}

static void files(void)
{
    s32 f;
    u64 n;
    struct { u8 v[52]; } s;
    struct { u8 type, length; char name[256]; } e;
    static char text[8];
    say_hex("made", (u32)(fs_mkdir("/dev_hdd0/x", 0777) | fs_open("/dev_hdd0/x/f", 01102, &f, 0, 0) | fs_write(f, "seven!!", 7, &n)));
    say_hex("size", call(809, f, &s));
    say_number("is", s.v[43]);
    fs_seek(f, 2, 0, &n);
    fs_read(f, text, 5, &n);
    say(text);
    say("\n");
    say_hex("safe", call(820, f) | (u32)fs_fstat(f, &s) | (u32)fs_stat("/dev_hdd0/x", &s) | (u32)fs_chmod("/dev_hdd0/x/f", 0600) | call(834, "/dev_hdd0/x/f", 0600));
    say_hex("not there", call(834, "/dev_hdd0/y", 0600));
    fs_close(f);
    fs_opendir("/dev_hdd0/x", &f);
    u32 names = 0;
    while (!fs_readdir(f, &e, &n) && n) names++;
    say_number("names", names);
    fs_closedir(f);
    say_hex("gone", (u32)(fs_unlink("/dev_hdd0/x/f") | fs_rmdir("/dev_hdd0/x")));
    u32 got = 5;
    call(402, 0, text, 8, &got);
    say_number("nobody types", got);
}

static void devices(void)
{
    static u8 old[12 + 127 * 5];
    static u32 can[32];
    struct { s32 length; u16 v[64]; } d;
    u32 type = 9;
    pad_init(7);
    pad_info(old);
    say_number("maker", old[12] << 8 | old[13]);
    say_number("kind", old[12 + 254] << 8 | old[13 + 254]);
    say_number("connected", old[12 + 508] * 10 + old[13 + 508]);
    pad_can_do(0, can);
    say_number("can do", can[0]);
    pad_data(0, &d);
    pad_data(0, &d);
    say_number("nothing new", (u64)d.length);
    pad_clear(0);
    pad_data_extra(0, &type, &d);
    say_number("told again", (u64)d.length + type);
    pad_pressure(0, 1);
    pad_data(0, &d);
    pad_clear(0);
    pad_data(0, &d);
    say_number("with pressure", (u64)d.length);
    pad_sensors(0, 1);
    pad_pressure(0, 0);
    pad_clear(0);
    pad_data(0, &d);
    say_number("with sensors", (u64)d.length);
    say_hex("neither on nor off", (u32)pad_pressure(0, 2));
    say_number("has both", (u64)(pad_has_pressure(0) + pad_has_sensors(0)));
    say_hex("no such port", (u32)pad_data(9, &d));
    pad_end();
    say_hex("modules", (u32)(module_start() | module_end() | util_unregister(0)));
    say_hex("no such place", (u32)util_unregister(4));
}

static void pictures(void)
{
    u32 context, io, table[2], offset;
    call(348, 0x300000, 0x400, &io);
    gcm_init(&context, 0x20000, 0x100000, io);
    say_hex("where we want it", (u32)gcm_map_at(io + 0x200000, 0x700000, 0x100000));
    say_hex("not twice", (u32)gcm_map_at(io + 0x200000, 0x800000, 0x100000));
    gcm_offset(io + 0x200010, &offset);
    say_hex("offset", offset);
    gcm_table(table);
    say_number("by the table", ((u16*)(u64)table[0])[(io >> 20) + 2]);
    say_number("and back", ((u16*)(u64)table[1])[7] - (io >> 20));
    say_number("reports", (u64)(gcm_report(2) - gcm_report(0)));
    gcm_buffer(1, 0x1000, 256, 64, 16);
    say_number("height", ((u32*)gcm_display())[7]);
    u8 current = 9;
    gcm_reset_status();
    gcm_at_once(1);
    gcm_current(&current);
    say_number("shown", current * 10 + gcm_status());
    gcm_mode(1);
    gcm_reset_status();
    say_number("prepared", (u64)gcm_prepare(context, 0));
    gcm_offset(((u32*)(u64)context)[2], &offset);
    gcm_control()[0] = offset;
    call(141, 100);
    gcm_current(&current);
    say_number("at once", current * 10 + gcm_status());
    gcm_reset_status();
    gcm_set_status();
    say_number("done, we say", gcm_status());
    const s64 t = system_time() - gcm_last();
    say(t >= 0 && t < 200 ? "just now\n" : "wrong time\n");
    const s64 before = gcm_beats();
    call(141, 100000);
    const s64 beats = gcm_beats() - before;
    say(beats == 5 || beats == 6 ? "six beats, or nearly\n" : "wrong number of beats\n");
    say_hex("only faster", (u32)(gcm_tile1() | gcm_tile2() | gcm_tile3() | gcm_tile4() | gcm_cull()));
    const struct { u8 mode, format, aspect, pad[9]; u32 pitch; } want = { 4, 0, 0, { 0 }, 2880 };
    struct { u8 v[12]; u32 pitch; } have;
    video_configure(0, &want, 0, 0);
    video_configuration(0, &have, 0);
    say_number("pitch", have.pitch);
    video_state(0, 0, &have);
    say_number("mode", have.v[8]);
}

// A console without a network and without a keyboard: everything starts, nothing is found, nothing is typed
static void network(void)
{
    static u32 parameters[3] = { 0, 0x20000, 0 };
    static u8 info[12 + 127];
    static struct { u32 lights, modifiers; s32 count; u16 keys[62]; } data;
    static u32 config[3];
    say_hex("network", (u32)net_start(parameters));
    volatile s32* number = (s32*)(u64)(u32)net_errno_at();
    volatile s32* host = (s32*)(u64)(u32)net_h_errno_at();
    say_number("high", (u64)net_errno_at() >> 32); // an address comes back as it is, not widened like an error number
    say_number("no name", (u64)(net_host_by_name("example.org") | net_host_by_address(parameters, 4, 2)));
    say_number("why", (u64)*host);
    say_hex("socket", (u32)net_socket(2, 1, 0));
    say_number("down", (u64)*number);
    const s64 all = net_connect(3, parameters, 16) + net_send(3, info, 4, 0) + net_receive(3, info, 4, 0) + net_send_to(3, info, 4, 0, parameters, 16) +
                    net_receive_from(3, info, 4, 0, 0, 0) + net_poll(info, 1, 0) + net_close(3) + net_shutdown(3, 2) + net_set_option(3, 0xffff, 4, info, 4) +
                    net_get_option(3, 0xffff, 4, info, config) + net_bind(3, parameters, 16);
    say_number("none", (u64)-all);
    say_number("bad", (u64)*number);
    say_hex("finished", (u32)net_finish());
    say_hex("keyboard", (u32)kb_init(2));
    kb_info(info);
    say_number("keyboards", info[3] * 10u + info[7]);
    data.count = 5;
    kb_read(0, &data);
    say_number("keys", (u64)data.count);
    kb_mode(0, 1);
    kb_code(0, 1);
    kb_config(0, config);
    say_number("set", config[0] * 100u + config[1] * 10u + config[2]);
    say_number("letter", (u64)(kb_letter(0, 2, 0, 0x04) * 1000 + kb_letter(0, 0, 0, 0x04)));
    say_hex("no such port", (u32)kb_clear(9));
    say_hex("lights", (u32)(kb_lights(0, 0) | kb_clear(0)));
    say_hex("keyboard ends", (u32)kb_end());
    // the edges: before a start, a start again, one port past the last, memory that isn't there, the letter table's corners
    say_hex("read before start", (u32)kb_read(0, &data));
    say_hex("start for 9", (u32)kb_init(9));
    say_hex("start twice", (u32)kb_init(2));
    kb_info(info);
    say_number("at most", info[3]);
    say_hex("info nowhere", (u32)(kb_info((void*)0x10) | kb_info((void*)(u64)0xFFFFFFF0u)));
    say_hex("read nowhere", (u32)kb_read(0, (void*)0x10));
    say_hex("port 7", (u32)kb_read(7, &data));
    say_hex("port 6", (u32)kb_read(6, &data));
    say_hex("config nowhere", (u32)kb_config(0, (void*)0x10));
    say_hex("mode 2", (u32)kb_mode(0, 2));
    say_number("caps a", (u64)kb_letter(0, 0, 2, 0x04));
    say_number("shift caps a", (u64)kb_letter(0, 2, 2, 0x04));
    say_number("right shift z", (u64)kb_letter(0, 0x20, 0, 0x1D));
    say_number("1 9 0", (u64)(kb_letter(0, 0, 0, 0x1E) * 10000 + kb_letter(0, 0, 0, 0x26) * 100 + kb_letter(0, 0, 0, 0x27)));
    say_hex("shift 1", (u32)kb_letter(0, 2, 0, 0x1E));
    say_number("space enter", (u64)(kb_letter(0, 0, 0, 0x2C) * 100 + kb_letter(0, 0, 0, 0x28)));
    say_hex("minus", (u32)kb_letter(0, 0, 0, 0x2D));
    say_number("high bits, control", (u64)(kb_letter(0, 0, 0, 0x10004) * 1000 + kb_letter(0, 1, 0, 0x04)));
    say_hex("ends", (u32)kb_end());
    say_hex("ends again", (u32)kb_end());
}

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    memory();
    threads();
    events();
    files();
    devices();
    pictures();
    network();
    return 0;
}
