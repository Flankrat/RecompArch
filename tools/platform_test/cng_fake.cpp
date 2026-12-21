// SPDX-License-Identifier: GPL-3.0-or-later
// For recomparch_cng_test: the fault-injecting CNG hash calls (see cng_fault.h). Each one counts itself
// and passes on to the real call unless the test asked it to fail.
#define CNG_FAKE_IMPL
#include "cng_fault.h"

CngFaultState g_cng{};
static const NTSTATUS kFail = static_cast<NTSTATUS>(0xC0000001L);   // STATUS_UNSUCCESSFUL

NTSTATUS WINAPI Fake_BCryptCreateHash(BCRYPT_ALG_HANDLE a, BCRYPT_HASH_HANDLE* h, PUCHAR o, ULONG on, PUCHAR s, ULONG sn, ULONG f)
{
    if (g_cng.failCreate) return kFail;
    const NTSTATUS st = BCryptCreateHash(a, h, o, on, s, sn, f);
    if (st >= 0) g_cng.creates++;
    return st;
}
NTSTATUS WINAPI Fake_BCryptHashData(BCRYPT_HASH_HANDLE h, PUCHAR p, ULONG n, ULONG f)
{
    g_cng.hashCalls++;
    if (g_cng.failHashAtCall && g_cng.hashCalls == g_cng.failHashAtCall) return kFail;
    return BCryptHashData(h, p, n, f);
}
NTSTATUS WINAPI Fake_BCryptFinishHash(BCRYPT_HASH_HANDLE h, PUCHAR o, ULONG n, ULONG f)
{
    g_cng.finishes++;
    if (g_cng.failFinish) return kFail;
    return BCryptFinishHash(h, o, n, f);
}
NTSTATUS WINAPI Fake_BCryptDestroyHash(BCRYPT_HASH_HANDLE h)
{
    g_cng.destroys++;
    return BCryptDestroyHash(h);
}
