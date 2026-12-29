/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Where ares's live recompiler puts its code: the function its sljit settings (thirdparty/sljitConfigPre.h) name. */
#include <sljit.h>

#include <nall/platform.hpp>
#include <nall/bump-allocator.hpp>

extern "C" void* sljit_nall_malloc_exec(sljit_uw size, void* data)
{
    return ((nall::bump_allocator*)data)->tryAcquire(size, false);
}
