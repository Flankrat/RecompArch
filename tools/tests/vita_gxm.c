/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_kernel.py: what the graphics library keeps, without drawing: its memory, sync objects, scenes and the display queue. System functions as in vita_threads.c. */
typedef unsigned u32;
#define SYSTEM(n, name, ...) __attribute__((naked, target("arm"), noinline)) int name(__VA_ARGS__) { __asm__("svc #" #n "\n bx lr"); }
SYSTEM(0x100, sceKernelExitProcess)
SYSTEM(0x101, sceClibPrintf, const char*, ...)
SYSTEM(0x102, sceKernelAllocMemBlock)
SYSTEM(0x103, sceKernelGetMemBlockBase)
SYSTEM(0x104, sceDisplaySetFrameBuf)
SYSTEM(0x105, sceDisplayWaitVblankStart)
SYSTEM(0x106, sceDisplayGetVcount)
SYSTEM(0x107, sceGxmInitialize)
SYSTEM(0x108, sceGxmTerminate)
SYSTEM(0x109, sceGxmMapMemory)
SYSTEM(0x10A, sceGxmUnmapMemory)
SYSTEM(0x10B, sceGxmMapVertexUsseMemory)
SYSTEM(0x10C, sceGxmMapFragmentUsseMemory)
SYSTEM(0x10D, sceGxmUnmapVertexUsseMemory)
SYSTEM(0x10E, sceGxmSyncObjectCreate)
SYSTEM(0x10F, sceGxmSyncObjectDestroy)
SYSTEM(0x110, sceGxmGetNotificationRegion)
SYSTEM(0x111, sceGxmNotificationWait)
SYSTEM(0x112, sceGxmDisplayQueueAddEntry)
SYSTEM(0x113, sceGxmDisplayQueueFinish)
SYSTEM(0x114, sceGxmCreateContext)
SYSTEM(0x115, sceGxmDestroyContext)
SYSTEM(0x116, sceGxmFinish)
SYSTEM(0x117, sceGxmCreateRenderTarget)
SYSTEM(0x118, sceGxmDestroyRenderTarget)
SYSTEM(0x119, sceGxmBeginScene)
SYSTEM(0x11A, sceGxmMidSceneFlush)
SYSTEM(0x11B, sceGxmEndScene)
SYSTEM(0x11C, sceKernelGetThreadId)
SYSTEM(0x11D, sceKernelDelayThread)
SYSTEM(0x11E, sceKernelFreeMemBlock)
SYSTEM(0x11F, sceKernelCreateThread)
SYSTEM(0x120, sceKernelStartThread)
SYSTEM(0x121, sceKernelWaitThreadEnd)
#define NORMAL 0x10000100

#define FAR __attribute__((noinline)) static
struct picture { u32 base; int number; };
struct notification { volatile u32* address; u32 value; };
static volatile u32* g_region;
static int g_main, g_elsewhere;
static char g_log[96];
static int g_at;
static void note(char c) { g_log[g_at++] = c; g_log[g_at] = 0; }

/* The program's own function, which the display queue runs for each picture in a thread of its own */
static void show(const void* data)
{
    const struct picture p = *(const struct picture*)data;
    const u32 frame[6] = { sizeof frame, p.base, 960, 0, 960, 544 };
    if (sceKernelGetThreadId() != g_main) g_elsewhere++;
    note((char)('0' + p.number));
    note((char)('a' + g_region[0]));                        /* how many scenes are drawn by now */
    sceDisplaySetFrameBuf(frame, 1);
    sceDisplayWaitVblankStart();
}
__attribute__((used)) void (*const g_show)(const void*) = show;

static u32 block(const char* name, u32 type, u32 size)
{
    u32 base = 0;
    sceKernelGetMemBlockBase(sceKernelAllocMemBlock(name, type, size, 0), &base);
    return base;
}

FAR void memory(u32 pool)
{
    u32 one = 77, two = 77, three = 77, four = 77;
    sceClibPrintf("map %x, again %x, inside %x, half a page %x, not to be used %x, nowhere %x\n", sceGxmMapMemory(pool, 0x10000, 3), sceGxmMapMemory(pool, 0x10000, 3),
                  sceGxmMapMemory(pool + 0x8000, 0x1000, 1), sceGxmMapMemory(pool + 0x10000, 0x800, 1), sceGxmMapMemory(pool + 0x10000, 0x1000, 0), sceGxmMapMemory(0x12345000, 0x1000, 1));
    sceGxmMapVertexUsseMemory(pool + 0x20000, 0x3000, &one);
    sceGxmMapVertexUsseMemory(pool + 0x30000, 0x1000, &two);
    sceGxmMapFragmentUsseMemory(pool + 0x20000, 0x1000, &three);
    sceGxmUnmapVertexUsseMemory(pool + 0x20000);
    sceGxmMapVertexUsseMemory(pool + 0x40000, 0x2000, &four);
    sceClibPrintf("code at %x %x %x, a gap %x, unmap %x, again %x\n", one, two, three, four, sceGxmUnmapMemory(pool), sceGxmUnmapMemory(pool));
}

FAR void frames(u32 pool, u32 pictures)
{
    static u32 host[0x800 / 4 + 2];
    const u32 context_is[11] = { (u32)host, sizeof host, pool, 0x20000, pool + 0x20000, 0x80000, pool + 0xA0000, 0x40000, pool + 0xE0000, 0x4000, 0x04000000 };
    const u32 small[11] = { (u32)host, 0x7FF, 0, 0, 0, 0, 0, 0, 0, 0, 0x04000000 }, elsewhere[11] = { (u32)host, 0x800, 0, 0, 0, 0, 0, 0, 0, 0, 0x03000000 };
    const u32 target_is[5] = { 0, 544u << 16 | 960, 1, 0, 0xFFFFFFFF }, no_target[5] = { 0, 544u << 16 | 4097, 1, 0, 0xFFFFFFFF };
    const u32 color[12] = { 0 };
    u32 context = 0, target = 0, sync[2] = { 0, 0 };
    const int bad = sceGxmCreateContext(small, &context), bank = sceGxmCreateContext(elsewhere, &context);
    sceClibPrintf("context %x, small %x, bank %x, ", sceGxmCreateContext(context_is, &context), bad, bank);
    sceClibPrintf("target %x, wide %x, sync %x %x, two %d\n", sceGxmCreateRenderTarget(target_is, &target), sceGxmCreateRenderTarget(no_target, &target), sceGxmSyncObjectCreate(&sync[0]),
                  sceGxmSyncObjectCreate(&sync[1]), sync[0] != sync[1]);
    const int early = sceGxmEndScene(context, 0, 0), flush = sceGxmMidSceneFlush(context, 0, 0, 0), flags = sceGxmBeginScene(context, 16, target, 0, 0, sync[0], color, 0);
    const int begun = sceGxmBeginScene(context, 0, target, 0, 0, 0, color, 0), twice = sceGxmBeginScene(context, 0, target, 0, 0, 0, color, 0), busy = sceGxmDestroyContext(context);
    struct notification n = { g_region + 5, 9 };
    const int half = sceGxmMidSceneFlush(context, 0, 0, &n);
    sceClibPrintf("end %x, flush %x, flags %x, begin %x, twice %x, busy %x, flushed %x %u, end %x\n", early, flush, flags, begun, twice, busy, half, g_region[5], sceGxmEndScene(context, 0, 0));
    /* Two buffers. A scene goes into the one that isn't shown: it waits for the screen, the picture waits for the scene, and we wait when two pictures are on their way */
    const u32 first = (u32)sceDisplayGetVcount();
    u32 at[8], drawn[8];
    for (int i = 0; i < 6; i++)
    {
        const int back = i & 1;
        const struct picture p = { pictures + (u32)back * 0x200000, i };
        const struct notification done = { g_region, (u32)i + 1 };
        sceGxmBeginScene(context, 0, target, 0, 0, sync[back], color, 0);
        sceGxmEndScene(context, 0, &done);
        drawn[i] = g_region[0];
        sceGxmDisplayQueueAddEntry(sync[!back], sync[back], &p);
        at[i] = (u32)sceDisplayGetVcount() - first;
    }
    sceClibPrintf("drawn at once");
    for (int i = 0; i < 6; i++) sceClibPrintf(" %u", drawn[i]);
    sceClibPrintf(", given at beat");
    for (int i = 0; i < 6; i++) sceClibPrintf(" %u", at[i]);
    const struct notification last = { g_region, 6 }, outside = { g_region + 512, 6 };
    const int waited = sceGxmNotificationWait(&last);
    const u32 seen = g_region[0];
    sceGxmFinish(context);
    sceGxmDisplayQueueFinish();
    sceClibPrintf("\nwaited %x %u, outside %x, at the end beat %u, shown %s, in another thread %d\n", waited, seen, sceGxmNotificationWait(&outside), (u32)sceDisplayGetVcount() - first, g_log, g_elsewhere);
    /* One buffer for both: it can only be shown when it was drawn, and drawn when it was shown */
    g_region[0] = 0;
    g_at = 0;
    for (int i = 0; i < 2; i++)
    {
        const struct picture p = { pictures, i };
        const struct notification done = { g_region, (u32)i + 1 };
        sceGxmBeginScene(context, 0, target, 0, 0, sync[0], color, 0);
        sceGxmEndScene(context, 0, &done);
        sceGxmDisplayQueueAddEntry(sync[0], sync[0], &p);
    }
    sceClibPrintf("nobody's %x, destroy %x %x %x, again %x, ", sceGxmDisplayQueueAddEntry(1, sync[0], color), sceGxmSyncObjectDestroy(sync[1]), sceGxmDestroyRenderTarget(target), sceGxmDestroyContext(context),
                  sceGxmDestroyContext(context));
    const int r = sceGxmTerminate();                        /* waits for the pictures on their way */
    sceClibPrintf("ended %x, shown %s, again %x\n", r, g_log, sceGxmTerminate());
}

/* A display queue for one picture: whoever waits for the place gets it when nothing else happens any more, and its picture is shown all the same */
FAR void one_place(u32 pictures)
{
    const u32 one[5] = { 0, 1, (u32)show, sizeof(struct picture), 0x100000 };
    u32 sync = 0;
    const int r = sceGxmInitialize(one);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    g_at = 0;
    sceGxmSyncObjectCreate(&sync);
    for (int i = 0; i < 4; i++)
    {
        const struct picture p = { pictures, i };
        sceGxmDisplayQueueAddEntry(sync, sync, &p);
    }
    const int finished = sceGxmDisplayQueueFinish();
    sceClibPrintf("one place %x %x, shown %s, ended %x\n", r, finished, g_log, sceGxmTerminate());
}

/* A picture that has to wait for its place: its data is taken when it is given, so the program may free that memory while it waits (review of #148, point 1) */
static u32 g_sync, g_given;
static int late_giver(u32 size, void* argument)
{
    (void)size;
    g_given = (u32)sceGxmDisplayQueueAddEntry(g_sync, g_sync, *(void**)argument);
    return 0;
}
FAR void freed_data(u32 pictures)
{
    const u32 one[5] = { 0, 1, (u32)show, sizeof(struct picture), 0x100000 };
    const struct picture first = { pictures, 0 };
    u32 base = 0;
    const int uid = sceKernelAllocMemBlock("data", 0x0C20D060, 0x1000, 0);
    sceKernelGetMemBlockBase(uid, &base);
    struct picture* const second = (struct picture*)base;          /* the picture that waits, in a block of its own */
    second->base = pictures;
    second->number = 1;
    const int r = sceGxmInitialize(one);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    g_at = 0;
    g_given = 77;
    sceGxmSyncObjectCreate(&g_sync);
    sceGxmDisplayQueueAddEntry(g_sync, g_sync, &first);             /* the one place is taken until this one has been shown */
    const int t = sceKernelCreateThread("giver", late_giver, NORMAL - 8, 0x1000, 0, 0, 0);
    void* argument = second;
    sceKernelStartThread(t, sizeof argument, &argument);
    sceKernelDelayThread(100);                                      /* the giver is waiting for the place by now */
    const int freed = sceKernelFreeMemBlock(uid);
    sceKernelWaitThreadEnd(t, 0, 0);
    const int finished = sceGxmDisplayQueueFinish();
    sceClibPrintf("freed while waiting %x %x %x %x, shown %s, ended %x\n", r, freed, g_given, finished, g_log, sceGxmTerminate());
}

/* Two scenes that end with the same notification word and are drawn in one go: whoever waits for the first value is woken all the same (review of #148, point 2) */
static u32 g_waited;
static int first_waiter(u32 size, void* argument)
{
    const struct notification one = { g_region + 1, 1 };
    (void)size;
    (void)argument;
    g_waited = (u32)sceGxmNotificationWait(&one);
    return 0;
}
FAR void same_word(u32 pool, u32 pictures)
{
    static u32 host[0x800 / 4 + 2];
    const u32 how[5] = { 0, 2, (u32)show, sizeof(struct picture), 0x100000 };
    const u32 context_is[11] = { (u32)host, sizeof host, pool, 0x20000, pool + 0x20000, 0x80000, pool + 0xA0000, 0x40000, pool + 0xE0000, 0x4000, 0x04000000 };
    const u32 target_is[5] = { 0, 544u << 16 | 960, 1, 0, 0xFFFFFFFF };
    const u32 color[12] = { 0 };
    const struct picture p = { pictures, 0 };
    u32 context = 0, target = 0, sync = 0, limit = 1000000;
    const int r = sceGxmInitialize(how);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    g_region[1] = 0;
    g_at = 0;
    g_waited = 77;
    sceGxmCreateContext(context_is, &context);
    sceGxmCreateRenderTarget(target_is, &target);
    sceGxmSyncObjectCreate(&sync);
    const int t = sceKernelCreateThread("waiter", first_waiter, NORMAL - 8, 0x1000, 0, 0, 0);
    sceKernelStartThread(t, 0, 0);
    sceKernelDelayThread(100);                                      /* it waits for the value 1 by now */
    sceGxmDisplayQueueAddEntry(sync, sync, &p);                     /* both scenes wait until this picture has been shown */
    for (u32 i = 1; i <= 2; i++)
    {
        const struct notification done = { g_region + 1, i };
        sceGxmBeginScene(context, 0, target, 0, 0, sync, color, 0);
        sceGxmEndScene(context, 0, &done);
    }
    const u32 held = g_region[1];
    sceGxmDisplayQueueFinish();
    sceGxmFinish(context);
    const int ended = sceKernelWaitThreadEnd(t, 0, &limit);
    sceClibPrintf("same word %x: held %u, waiter %x %x, word %u, ", r, held, ended, g_waited, g_region[1]);
    sceGxmDestroyRenderTarget(target);
    sceGxmDestroyContext(context);
    sceClibPrintf("ended %x\n", sceGxmTerminate());
}

/* A picture waits for its place while sceGxmTerminate waits for the queue to empty, Terminate having come first: when the place comes the library is ended,
   and the waiting picture is told so instead of waiting for ever (follow-up of the review of #148) */
static int terminate_giver(u32 size, void* argument)
{
    (void)size;
    sceKernelDelayThread(50);                                       /* Terminate waits by now; the one place is still taken */
    g_given = (u32)sceGxmDisplayQueueAddEntry(g_sync, g_sync, *(void**)argument);
    return 0;
}
FAR void terminate_waiting(u32 pictures)
{
    const u32 one[5] = { 0, 1, (u32)show, sizeof(struct picture), 0x100000 };
    const struct picture first = { pictures, 0 }, second = { pictures, 1 };
    u32 limit = 1000000;
    const int r = sceGxmInitialize(one);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    g_region[0] = 0;
    g_at = 0;
    g_given = 77;
    sceGxmSyncObjectCreate(&g_sync);
    sceGxmDisplayQueueAddEntry(g_sync, g_sync, &first);
    const int t = sceKernelCreateThread("giver", terminate_giver, NORMAL - 8, 0x1000, 0, 0, 0);
    const void* argument = &second;
    sceKernelStartThread(t, sizeof argument, &argument);
    const int ended = sceGxmTerminate();
    const int waited = sceKernelWaitThreadEnd(t, 0, &limit);
    sceClibPrintf("terminated while waiting %x: ended %x, giver %x %x, shown %s\n", r, ended, waited, g_given, g_log);
}

/* The sync object of a picture that waits for its place is destroyed meanwhile: nothing is queued, and the call says so (follow-up of the review of #148).
   The first picture uses another sync object, so only the waiting picture names g_sync; a new sync object made right after the destroy must not get its
   handle while that picture still waits (#189's hands-on review: otherwise the picture would be queued on the new object's events) */
FAR void destroyed_waiting(u32 pictures)
{
    const u32 one[5] = { 0, 1, (u32)show, sizeof(struct picture), 0x100000 };
    const struct picture first = { pictures, 0 }, second = { pictures, 1 };
    u32 limit = 1000000, other = 0, fresh = 0;
    const int r = sceGxmInitialize(one);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    g_region[0] = 0;
    g_at = 0;
    g_given = 77;
    sceGxmSyncObjectCreate(&other);
    sceGxmSyncObjectCreate(&g_sync);
    sceGxmDisplayQueueAddEntry(other, other, &first);               /* the queue names `other`: only the waiting picture names g_sync */
    const int t = sceKernelCreateThread("giver", late_giver, NORMAL - 8, 0x1000, 0, 0, 0);
    const void* argument = &second;
    sceKernelStartThread(t, sizeof argument, &argument);
    sceKernelDelayThread(100);                                      /* the giver waits for the place by now */
    const u32 old = g_sync;
    const int destroyed = sceGxmSyncObjectDestroy(g_sync);
    sceGxmSyncObjectCreate(&fresh);                                 /* must not get the handle the waiting picture still names */
    const int waited = sceKernelWaitThreadEnd(t, 0, &limit);        /* (with a limit: a fault fails here at once instead of hanging the test) */
    const int finished = sceGxmDisplayQueueFinish();
    sceGxmSyncObjectDestroy(fresh);
    sceGxmSyncObjectDestroy(other);
    sceClibPrintf("destroyed while waiting %x: %x, fresh got old handle %d, giver %x %x, finished %x, shown %s, ended %x\n", r, destroyed, fresh == old, waited, g_given, finished, g_log,
                  sceGxmTerminate());
}

/* A sync object is destroyed while a scene and a picture still name it, and a new one is made at once. The new one must not get the old handle:
   else the old scene's and picture's events count on it, and its own scene is drawn before the picture it waits for has been shown (review of #148) */
FAR void reused_handle(u32 pool, u32 pictures)
{
    static u32 host[0x800 / 4 + 2];
    const u32 how[5] = { 0, 2, (u32)show, sizeof(struct picture), 0x100000 };
    const u32 context_is[11] = { (u32)host, sizeof host, pool, 0x20000, pool + 0x20000, 0x80000, pool + 0xA0000, 0x40000, pool + 0xE0000, 0x4000, 0x04000000 };
    const u32 target_is[5] = { 0, 544u << 16 | 960, 1, 0, 0xFFFFFFFF };
    const u32 color[12] = { 0 };
    const struct picture p0 = { pictures, 0 }, p1 = { pictures + 0x200000, 1 };
    u32 context = 0, target = 0, a = 0, b = 0;
    const int r = sceGxmInitialize(how);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    const struct notification one = { g_region, 1 }, two = { g_region, 2 };
    g_region[0] = 0;
    g_at = 0;
    sceGxmCreateContext(context_is, &context);
    sceGxmCreateRenderTarget(target_is, &target);
    sceGxmSyncObjectCreate(&a);
    sceGxmDisplayQueueAddEntry(a, a, &p0);                          /* shown at once, for a beat */
    sceGxmBeginScene(context, 0, target, 0, 0, a, color, 0);        /* waits until p0 has been shown */
    sceGxmEndScene(context, 0, &one);
    const int destroyed = sceGxmSyncObjectDestroy(a);
    sceGxmSyncObjectCreate(&b);
    sceGxmDisplayQueueAddEntry(b, b, &p1);                          /* shown after p0 */
    sceGxmBeginScene(context, 0, target, 0, 0, b, color, 0);        /* waits until p1 has been shown */
    sceGxmEndScene(context, 0, &two);
    sceGxmDisplayQueueFinish();
    sceGxmFinish(context);
    sceClibPrintf("reused %x: destroyed %x, same handle %d, shown %s, drawn %u, ", r, destroyed, a == b, g_log, g_region[0]);
    sceGxmDestroyRenderTarget(target);
    sceGxmDestroyContext(context);
    sceGxmSyncObjectDestroy(b);
    sceClibPrintf("ended %x\n", sceGxmTerminate());
}

/* The same with a scene that is begun but not ended yet when its sync object is destroyed: the open scene still names the handle */
FAR void reused_open(u32 pool, u32 pictures)
{
    static u32 host[0x800 / 4 + 2];
    const u32 how[5] = { 0, 2, (u32)show, sizeof(struct picture), 0x100000 };
    const u32 context_is[11] = { (u32)host, sizeof host, pool, 0x20000, pool + 0x20000, 0x80000, pool + 0xA0000, 0x40000, pool + 0xE0000, 0x4000, 0x04000000 };
    const u32 target_is[5] = { 0, 544u << 16 | 960, 1, 0, 0xFFFFFFFF };
    const u32 color[12] = { 0 };
    const struct picture p1 = { pictures + 0x200000, 1 };
    u32 context = 0, target = 0, a = 0, b = 0;
    const int r = sceGxmInitialize(how);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    const struct notification one = { g_region, 1 }, two = { g_region, 2 };
    g_region[0] = 0;
    g_at = 0;
    sceGxmCreateContext(context_is, &context);
    sceGxmCreateRenderTarget(target_is, &target);
    sceGxmSyncObjectCreate(&a);
    sceGxmBeginScene(context, 0, target, 0, 0, a, color, 0);        /* open while a is destroyed, and nothing else names a */
    const int destroyed = sceGxmSyncObjectDestroy(a);
    sceGxmSyncObjectCreate(&b);
    sceGxmDisplayQueueAddEntry(b, b, &p1);
    sceGxmEndScene(context, 0, &one);
    sceGxmBeginScene(context, 0, target, 0, 0, b, color, 0);        /* waits until p1 has been shown */
    sceGxmEndScene(context, 0, &two);
    sceGxmDisplayQueueFinish();
    sceGxmFinish(context);
    sceClibPrintf("reused while open %x: destroyed %x, same handle %d, shown %s, drawn %u, ", r, destroyed, a == b, g_log, g_region[0]);
    sceGxmDestroyRenderTarget(target);
    sceGxmDestroyContext(context);
    sceGxmSyncObjectDestroy(b);
    sceClibPrintf("ended %x\n", sceGxmTerminate());
}

/* A program that never waits for the screen (its function gives the picture away and comes back at once) is held back by the graphics processor alone: a scene
   isn't through the moment it is given, sceGxmFinish waits for it, a program that looks at the notification's word all the time without calling anything sees
   it change, forty scenes take forty times as long as one, and between two beats of the screen only so many can be drawn */
static void show_now(const void* data)
{
    const struct picture p = *(const struct picture*)data;
    const u32 frame[6] = { sizeof frame, p.base, 960, 0, 960, 544 };
    sceDisplaySetFrameBuf(frame, 1);
}
__attribute__((used)) void (*const g_showNow)(const void*) = show_now;
FAR void never_waits(u32 pool, u32 pictures)
{
    static u32 host[0x800 / 4 + 2];
    const u32 how[5] = { 0, 2, (u32)show_now, sizeof(struct picture), 0x100000 };
    const u32 context_is[11] = { (u32)host, sizeof host, pool, 0x20000, pool + 0x20000, 0x80000, pool + 0xA0000, 0x40000, pool + 0xE0000, 0x4000, 0x04000000 };
    const u32 target_is[5] = { 0, 544u << 16 | 960, 1, 0, 0xFFFFFFFF };
    const u32 color[12] = { 0 };
    u32 context = 0, target = 0, sync[2] = { 0, 0 }, scenes = 0;
    const int r = sceGxmInitialize(how);
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    g_region[0] = 0;
    sceGxmCreateContext(context_is, &context);
    sceGxmCreateRenderTarget(target_is, &target);
    for (int i = 0; i < 2; i++) sceGxmSyncObjectCreate(&sync[i]);
    const struct notification first = { g_region, 1 };
    sceGxmBeginScene(context, 0, target, 0, 0, 0, color, 0);
    sceGxmEndScene(context, 0, &first);
    const u32 held = g_region[0];
    sceGxmFinish(context);
    const u32 finished = g_region[0];
    const struct notification second = { g_region, 2 };
    u32 looks = 0;
    sceGxmBeginScene(context, 0, target, 0, 0, 0, color, 0);
    sceGxmEndScene(context, 0, &second);
    while (g_region[0] != 2 && looks < 5000000) looks++;
    sceDisplayWaitVblankStart();
    const u32 before = (u32)sceDisplayGetVcount();
    for (int i = 0; i < 40; i++)
    {
        sceGxmBeginScene(context, 0, target, 0, 0, 0, color, 0);
        sceGxmEndScene(context, 0, 0);
    }
    sceGxmFinish(context);
    const u32 forty = (u32)sceDisplayGetVcount() - before;
    sceDisplayWaitVblankStart();
    for (const u32 begin = (u32)sceDisplayGetVcount(); (u32)sceDisplayGetVcount() - begin < 10 && scenes < 5000; scenes++)
    {
        const struct picture p = { pictures + (scenes & 1) * 0x200000, 0 };
        sceGxmBeginScene(context, 0, target, 0, 0, sync[scenes & 1], color, 0);
        sceGxmEndScene(context, 0, 0);
        sceGxmDisplayQueueAddEntry(sync[~scenes & 1], sync[scenes & 1], &p);
    }
    sceClibPrintf("never waits %x: given %u, finished %u, seen %d, forty scenes %u beats, more than one scene a beat %d, fewer than thirty %d, ", r, held, finished, looks && looks < 5000000, forty, scenes > 10, scenes < 300);
    sceGxmFinish(context);
    sceGxmDisplayQueueFinish();
    sceGxmDestroyRenderTarget(target);
    sceGxmDestroyContext(context);
    sceClibPrintf("ended %x\n", sceGxmTerminate());
}

/* What a scene's time depends on, and what waits for it. All scenes here are empty.
   - Its valid region counts, not its target: forty small ones in the largest target there is take less than a beat, ten whole ones 335 ms (20 beats). A region
     larger than the target is the whole target
   - At most 64 are on their way: after two hundred whole screens (209 ms) nobody waited for, sceGxmFinish has four beats left to wait, not twelve
   - A sync object that only a scene at work names (nothing waits any more) is destroyed: a new one gets its handle only when that scene is through
   - sceGxmTerminate waits for scenes at work too: forty whole screens, two beats */
static u32 g_open[3];                                               /* context, target, sync object */
FAR void scenes_of(int count, u32 context, u32 target, u32 sync, const u32* region)
{
    const u32 color[12] = { 0 };
    for (int i = 0; i < count; i++)
    {
        sceGxmBeginScene(context, 0, target, region, 0, sync, color, 0);
        sceGxmEndScene(context, 0, 0);
    }
}
FAR u32 finish_beats(u32 context, u32 before)
{
    sceGxmFinish(context);
    return (u32)sceDisplayGetVcount() - before;
}
FAR u32 next_beat(void)
{
    sceDisplayWaitVblankStart();
    return (u32)sceDisplayGetVcount();
}
/* A display function that gives more scenes than may be on their way, all of them waiting for this very picture: it must not be made to wait for them */
static void show_and_draw(const void* data)
{
    show_now(data);
    scenes_of(70, g_open[0], g_open[1], g_open[2], 0);
}
__attribute__((used)) void (*const g_showAndDraw)(const void*) = show_and_draw;
FAR void scene_times(u32 pool, u32 pictures)
{
    static u32 host[0x800 / 4 + 2];
    const u32 how[5] = { 0, 2, (u32)show_and_draw, sizeof(struct picture), 0x100000 };
    const u32 context_is[11] = { (u32)host, sizeof host, pool, 0x20000, pool + 0x20000, 0x80000, pool + 0xA0000, 0x40000, pool + 0xE0000, 0x4000, 0x04000000 };
    const u32 screen_is[5] = { 0, 544u << 16 | 960, 1, 0, 0xFFFFFFFF }, largest_is[5] = { 0, 4096u << 16 | 4096, 1, 0, 0xFFFFFFFF };
    const u32 small[2] = { 63, 63 }, huge[2] = { 0xFFFFFFFF, 0xFFFFFFFF };
    const struct picture p = { pictures, 0 };
    u32 context = 0, screen = 0, largest = 0, a = 0, b = 0, later = 0;
    const int r = sceGxmInitialize(how);
    sceGxmCreateContext(context_is, &context);
    sceGxmCreateRenderTarget(screen_is, &screen);
    sceGxmCreateRenderTarget(largest_is, &largest);
    u32 before = next_beat();
    scenes_of(40, context, largest, 0, small);
    sceClibPrintf("times %x: small regions %u, ", r, finish_beats(context, before));
    before = next_beat();
    scenes_of(10, context, largest, 0, huge);
    sceClibPrintf("whole %u, ", finish_beats(context, before));
    before = next_beat();
    scenes_of(200, context, screen, 0, 0);
    const u32 given = (u32)sceDisplayGetVcount();
    const u32 left = finish_beats(context, given);
    sceClibPrintf("two hundred %u beats, %d of them left at the end, ", (u32)sceDisplayGetVcount() - before, left >= 3 && left <= 4 ? 4 : (int)left);
    sceGxmSyncObjectCreate(&a);
    scenes_of(1, context, screen, a, 0);
    sceGxmSyncObjectDestroy(a);
    sceGxmSyncObjectCreate(&b);
    sceGxmFinish(context);
    sceGxmSyncObjectCreate(&later);
    sceClibPrintf("handle of a scene at work: at once %d, later %d, ", a == b, a == later);
    g_open[0] = context, g_open[1] = screen, g_open[2] = b;
    sceGxmDisplayQueueAddEntry(b, b, &p);
    sceClibPrintf("given by the display's thread %x, ", sceGxmDisplayQueueFinish());
    sceGxmFinish(context);
    before = next_beat();
    scenes_of(40, context, screen, 0, 0);
    const int ended = sceGxmTerminate();
    sceClibPrintf("ended %x after %u beats\n", ended, (u32)sceDisplayGetVcount() - before);
}

int start(void)
{
    const u32 how[5] = { 0, 2, (u32)show, sizeof(struct picture), 0x100000 }, odd[5] = { 0, 2, (u32)show, sizeof(struct picture), 0x1000 }, many[5] = { 0, 17, (u32)show, 8, 0x100000 },
              large[5] = { 0, 16, (u32)show, 64, 0x100000 }, quiet[5] = { 0x10000, 0, 0, 0, 0x100000 };
    u32 none = 0;
    const u32 pool = block("pool", 0x0C20D060, 0x100000), pictures = block("pictures", 0x09408060, 0x400000);
    g_main = sceKernelGetThreadId();
    sceClibPrintf("before %x %x %x, ", sceGxmMapMemory(pool, 0x1000, 3), sceGxmSyncObjectCreate(&none), sceGxmTerminate());
    sceClibPrintf("nothing %x, buffer %x, many %x, large %x, ", sceGxmInitialize(0), sceGxmInitialize(odd), sceGxmInitialize(many), sceGxmInitialize(large));
    sceClibPrintf("yes %x, twice %x\n", sceGxmInitialize(how), sceGxmInitialize(how));
    g_region = (volatile u32*)sceGxmGetNotificationRegion();
    memory(pool);
    frames(pool, pictures);
    one_place(pictures);
    freed_data(pictures);
    same_word(pool, pictures);
    terminate_waiting(pictures);
    destroyed_waiting(pictures);
    reused_handle(pool, pictures);
    reused_open(pool, pictures);
    never_waits(pool, pictures);
    scene_times(pool, pictures);
    sceClibPrintf("without a queue %x, %x %x, ", sceGxmInitialize(quiet), sceGxmDisplayQueueFinish(), sceGxmDisplayQueueAddEntry(1, 1, &none));
    sceClibPrintf("ended %x\n", sceGxmTerminate());
    sceKernelExitProcess(0);
    return 0;
}
