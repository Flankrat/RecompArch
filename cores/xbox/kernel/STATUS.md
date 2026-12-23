# RecompArch's own kernel functions for the original Xbox

Made by `python tools/tests/test_xbox_kernel.py --write` from `xk_seam.c`, `xk_numbers.c` and the
groups' tables; a tools test fails when it is out of date. How the choice works: `xk_seam.h`.

The console's kernel has 371 exports, 337 of them functions. RecompArch has 44 functions and 11 data exports of its own;
0 are used by default. All others are xboxrecomp's.

| Number | Name | Bytes | Table | Default |
|---|---|---|---|---|
| 1 | AvGetSavedDataAddress | 0 | xk_group5 | xboxrecomp |
| 2 | AvSendTVEncoderOption | 16 | xk_group5 | xboxrecomp |
| 3 | AvSetDisplayMode | 24 | xk_group5 | xboxrecomp |
| 4 | AvSetSavedDataAddress | 4 | xk_group5 | xboxrecomp |
| 8 | DbgPrint | 0 | xk_group4 | xboxrecomp |
| 15 | ExAllocatePoolWithTag | 8 | xk_group6 | xboxrecomp |
| 17 | ExFreePool | 4 | xk_group6 | xboxrecomp |
| 23 | ExQueryPoolBlockSize | 4 | xk_group6 | xboxrecomp |
| 24 | ExQueryNonVolatileSetting | 20 | xk_group3 | xboxrecomp |
| 40 | HalDiskCachePartitionCount | data | xk_group3 | xboxrecomp |
| 46 | HalReadWritePCISpace | 24 | xk_group5 | xboxrecomp |
| 47 | HalRegisterShutdownNotification | 8 | xk_group4 | xboxrecomp |
| 49 | HalReturnToFirmware | 4 | xk_group4 | xboxrecomp |
| 95 | KeBugCheck | 4 | xk_group4 | xboxrecomp |
| 125 | KeQueryInterruptTime | 0 | xk_group2 | xboxrecomp |
| 128 | KeQuerySystemTime | 4 | xk_group2 | xboxrecomp |
| 139 | KeRestoreFloatingPointState | 4 | xk_group2 | xboxrecomp |
| 142 | KeSaveFloatingPointState | 4 | xk_group2 | xboxrecomp |
| 151 | KeStallExecutionProcessor | 4 | xk_group2 | xboxrecomp |
| 156 | KeTickCount | data | xk_group2 | xboxrecomp |
| 164 | LaunchDataPage | data | xk_group4 | xboxrecomp |
| 165 | MmAllocateContiguousMemory | 4 | xk_group6 | xboxrecomp |
| 166 | MmAllocateContiguousMemoryEx | 20 | xk_group6 | xboxrecomp |
| 168 | MmClaimGpuInstanceMemory | 8 | xk_group6 | xboxrecomp |
| 171 | MmFreeContiguousMemory | 4 | xk_group6 | xboxrecomp |
| 173 | MmGetPhysicalAddress | 4 | xk_group6 | xboxrecomp |
| 175 | MmLockUnlockBufferPages | 12 | xk_group6 | xboxrecomp |
| 176 | MmLockUnlockPhysicalPage | 8 | xk_group6 | xboxrecomp |
| 178 | MmPersistContiguousMemory | 12 | xk_group6 | xboxrecomp |
| 179 | MmQueryAddressProtect | 4 | xk_group6 | xboxrecomp |
| 180 | MmQueryAllocationSize | 4 | xk_group6 | xboxrecomp |
| 181 | MmQueryStatistics | 4 | xk_group6 | xboxrecomp |
| 182 | MmSetAddressProtect | 12 | xk_group6 | xboxrecomp |
| 184 | NtAllocateVirtualMemory | 20 | xk_group6 | xboxrecomp |
| 199 | NtFreeVirtualMemory | 12 | xk_group6 | xboxrecomp |
| 217 | NtQueryVirtualMemory | 8 | xk_group6 | xboxrecomp |
| 269 | RtlCompareMemoryUlong | 12 | xk_group1 | xboxrecomp |
| 279 | RtlEqualString | 12 | xk_group1 | xboxrecomp |
| 289 | RtlInitAnsiString | 8 | xk_group1 | xboxrecomp |
| 301 | RtlNtStatusToDosError | 4 | xk_group1 | xboxrecomp |
| 304 | RtlTimeFieldsToTime | 8 | xk_group1 | xboxrecomp |
| 305 | RtlTimeToTimeFields | 8 | xk_group1 | xboxrecomp |
| 322 | XboxHardwareInfo | data | xk_group3 | xboxrecomp |
| 323 | XboxHDKey | data | xk_group3 | xboxrecomp |
| 324 | XboxKrnlVersion | data | xk_group3 | xboxrecomp |
| 325 | XboxSignatureKey | data | xk_group3 | xboxrecomp |
| 326 | XeImageFileName | data | xk_group3 | xboxrecomp |
| 335 | XcSHAInit | 4 | xk_group1 | xboxrecomp |
| 336 | XcSHAUpdate | 12 | xk_group1 | xboxrecomp |
| 337 | XcSHAFinal | 8 | xk_group1 | xboxrecomp |
| 340 | XcHMAC | 28 | xk_group1 | xboxrecomp |
| 354 | XboxAlternateSignatureKeys | data | xk_group3 | xboxrecomp |
| 356 | HalBootSMCVideoMode | data | xk_group3 | xboxrecomp |
| 357 | IdexChannelObject | data | xk_group3 | xboxrecomp |
| 360 | HalInitiateShutdown | 0 | xk_group4 | xboxrecomp |

These change over only together:

- SHA-1 (one context): 335, 336, 337
- the clock (one starting point): 125, 128, 156
- floating point state (one store): 139, 142
- the picture's kept address: 1, 4
- the display mode (the answer decides the mode): 2, 3
- ending and restarting (one list, one page): 47, 49, 164, 360
- memory (one book of pages): 15, 17, 23, 165, 166, 168, 171, 173, 175, 176, 178, 179, 180, 181, 182, 184, 199, 217
- files (one record per open file): 67, 69, 190, 196, 198, 200, 202, 203, 207, 211, 215, 218, 219, 226, 236, 327, 328
- threads and interrupts (one scheduler): 44, 97, 98, 99, 100, 107, 109, 113, 119, 124, 129, 137, 143, 144, 145, 149, 150, 153, 158, 159, 160, 161, 189, 193, 205, 222, 224, 225, 231, 233, 234, 238, 255, 258, 277, 291, 294
