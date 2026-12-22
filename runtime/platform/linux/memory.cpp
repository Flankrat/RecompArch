// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../kernel/memory.h"
#include "../../log.h"
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstring>

// Guest memory: a 4 GiB reservation in which shared-memory files are mapped several times, so
// the cached, uncached and physical windows of the console all see the same bytes. (Every view
// starts and ends on a multiple of 64 KiB, so Apple silicon's 16 KiB pages fit as 4 KiB ones do.)

uint8_t* g_base = nullptr;

namespace
{
// An anonymous memory file of `size` bytes, or -1 (with an error logged).
int MakeMemFile(const char* label, size_t size)
{
#ifdef __APPLE__
    // (macOS has no memfd_create: a named shared memory object whose name is taken away again at
    // once, so nothing else can open it and nothing is left behind. Names hold 31 characters.)
    char name[32];
    snprintf(name, sizeof(name), "/ra%d.%.20s", (int)getpid(), label);
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) shm_unlink(name);
#else
    int fd = memfd_create(label, MFD_CLOEXEC);
#endif
    if (fd < 0)
    {
        LOG_ERROR("guest memory: could not create the memory file {}: {}", label, strerror(errno));
        return -1;
    }
    if (ftruncate(fd, (off_t)size) != 0)
    {
        LOG_ERROR("guest memory: could not size the memory file {} to {:#x} bytes: {}", label, size,
                  strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

// Maps `size` bytes of `fd` (from offset 0) exactly at base + addr; false (logged) if it lands elsewhere.
bool MapView(uint8_t* base, uint32_t addr, int fd, size_t size)
{
    void* want = base + addr;
    void* got = mmap(want, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    if (got != want)
    {
        LOG_ERROR("guest memory: mapping a view at guest address {:#010x} failed: {}", addr, strerror(errno));
        return false;
    }
    return true;
}
}  // namespace

bool Memory_Init()
{
    // 1. Reserve the whole 32-bit guest address space; nothing in it is usable yet.
    void* res = mmap(nullptr, 0x100000000ull, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (res == MAP_FAILED)
    {
        LOG_ERROR("Could not reserve the 4 GiB of address space for guest memory: {}", strerror(errno));
        return false;
    }
    uint8_t* base = (uint8_t*)res;

    // 2. The backing memory: MEM1, MEM2, the locked cache and the fake virtual memory.
    int mem1 = MakeMemFile("guest-mem1", MEM1_MAP_SIZE);
    int mem2 = MakeMemFile("guest-mem2", MEM2_SIZE);
    int lc = MakeMemFile("guest-locked-cache", 0x10000);
    int vmem = MakeMemFile("guest-fake-vmem", FAKE_VMEM_SIZE);
    // Closes whatever was opened (the mappings keep their memory alive).
    auto closeAll = [&] {
        for (int fd : {mem1, mem2, lc, vmem})
            if (fd >= 0) close(fd);
    };
    if (mem1 < 0 || mem2 < 0 || lc < 0 || vmem < 0)
    {
        closeAll();
        return false;
    }

    // 3. Views, in this order: fake vmem, the main windows of MEM1/MEM2, the locked cache,
    //    then MEM1's mirrors above its 32 MiB.
    struct View { uint32_t addr; int fd; size_t size; };
    const View views[] = {
        {FAKE_VMEM_ADDR, vmem, FAKE_VMEM_SIZE},
        {0x00000000, mem1, MEM1_MAP_SIZE},
        {0x10000000, mem2, MEM2_SIZE},
        {0x80000000, mem1, MEM1_MAP_SIZE},
        {0x90000000, mem2, MEM2_SIZE},
        {0xC0000000, mem1, MEM1_MAP_SIZE},
        {0xD0000000, mem2, MEM2_SIZE},
        {LOCKED_CACHE_ADDR, lc, 0x10000},
        {0x02000000, mem1, MEM1_MAP_SIZE},
        {0x04000000, mem1, MEM1_MAP_SIZE},
        {0x06000000, mem1, MEM1_MAP_SIZE},
        {0x82000000, mem1, MEM1_MAP_SIZE},
        {0x84000000, mem1, MEM1_MAP_SIZE},
        {0x86000000, mem1, MEM1_MAP_SIZE},
        {0xC2000000, mem1, MEM1_MAP_SIZE},
        {0xC4000000, mem1, MEM1_MAP_SIZE},
        {0xC6000000, mem1, MEM1_MAP_SIZE},
    };
    for (const View& v : views)
    {
        if (!MapView(base, v.addr, v.fd, v.size))
        {
            closeAll();
            return false;
        }
    }

    // 4. The descriptors are no longer needed.
    closeAll();
    g_base = base;
    LOG_INFO("guest memory: address space reserved at {}", (void*)base);
    return true;
}
