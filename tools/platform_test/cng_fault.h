// SPDX-License-Identifier: GPL-3.0-or-later
// For recomparch_cng_test: force-included into runtime/platform/win32/sha1.cpp and md5.cpp (CMake: /FI),
// so the four CNG hash calls those files make go to cng_fake.cpp. It lets a test make each call fail on
// demand and count how many hash handles were created and destroyed.
#pragma once
#include <windows.h>
#include <bcrypt.h>

struct CngFaultState
{
    bool failCreate;      // BCryptCreateHash returns STATUS_UNSUCCESSFUL, handle untouched
    int failHashAtCall;   // the n-th BCryptHashData call (1-based) fails; 0 = never
    bool failFinish;      // BCryptFinishHash fails without writing the output
    int hashCalls, creates, destroys, finishes;
};
extern CngFaultState g_cng;

NTSTATUS WINAPI Fake_BCryptCreateHash(BCRYPT_ALG_HANDLE, BCRYPT_HASH_HANDLE*, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
NTSTATUS WINAPI Fake_BCryptHashData(BCRYPT_HASH_HANDLE, PUCHAR, ULONG, ULONG);
NTSTATUS WINAPI Fake_BCryptFinishHash(BCRYPT_HASH_HANDLE, PUCHAR, ULONG, ULONG);
NTSTATUS WINAPI Fake_BCryptDestroyHash(BCRYPT_HASH_HANDLE);

#ifndef CNG_FAKE_IMPL
#define BCryptCreateHash Fake_BCryptCreateHash
#define BCryptHashData Fake_BCryptHashData
#define BCryptFinishHash Fake_BCryptFinishHash
#define BCryptDestroyHash Fake_BCryptDestroyHash
#endif
