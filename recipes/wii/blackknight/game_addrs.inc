// Made by tools/game_addrs.py from recipes/wii/blackknight/game_addrs.txt; do not edit by hand.
// One GAME_ADDR line per game address, one address column per release:
//
//        name,                     kind, RENE8P,     RENP8P,     RENJ8P
GAME_ADDR(OSSaveContext,            FUNC, 0x8053DAB0, 0x8053D9F0, 0x8053DB60)
GAME_ADDR(OSLoadContext,            FUNC, 0x8053DB30, 0x8053DA70, 0x8053DBE0)
GAME_ADDR(OSInitContext,            FUNC, 0x8053DC94, 0x8053DBD4, 0x8053DD44)
GAME_ADDR(OSEnableInterrupts,       FUNC, 0x80541740, 0x80541680, 0x805417F0)
GAME_ADDR(OSReport,                 FUNC, 0x8053E07C, 0x8053DFBC, 0x8053E12C)
GAME_ADDR(OSPanic,                  FUNC, 0x8053E10C, 0x8053E04C, 0x8053E1BC)
GAME_ADDR(OSFatal,                  FUNC, 0x8054024C, 0x8054018C, 0x805402FC)
GAME_ADDR(VIGetRetraceCount,        FUNC, 0x80554C58, 0x80554B98, 0x80554D08)
GAME_ADDR(OSExceptionTable,         DATA, 0x80805028, 0x80804F68, 0x808050E8)   // holds the handler table's address; the game reads it at r13-5784
GAME_ADDR(WPADInit,                 FUNC, 0x803D3750, 0x803D3690, 0x803D3800)
GAME_ADDR(WPADGetStatus,            FUNC, 0x803D37D0, 0x803D3710, 0x803D3880)
GAME_ADDR(WPADGetRadioSensitivity,  FUNC, 0x803D37D4, 0x803D3714, 0x803D3884)
GAME_ADDR(WPADGetAccGravityUnit,    FUNC, 0x803D4910, 0x803D4850, 0x803D49C0)
GAME_ADDR(WPADDisconnect,           FUNC, 0x803D4A0C, 0x803D494C, 0x803D4ABC)
GAME_ADDR(WPADProbe,                FUNC, 0x803D4B58, 0x803D4A98, 0x803D4C08)
GAME_ADDR(WPADSetSamplingCallback,  FUNC, 0x803D4BE4, 0x803D4B24, 0x803D4C94)
GAME_ADDR(WPADSetConnectCallback,   FUNC, 0x803D4C6C, 0x803D4BAC, 0x803D4D1C)
GAME_ADDR(WPADSetExtensionCallback, FUNC, 0x803D4CF4, 0x803D4C34, 0x803D4DA4)
GAME_ADDR(WPADGetDataFormat,        FUNC, 0x803D4D50, 0x803D4C90, 0x803D4E00)
GAME_ADDR(WPADSetDataFormat,        FUNC, 0x803D4D94, 0x803D4CD4, 0x803D4E44)
GAME_ADDR(WPADGetInfoAsync,         FUNC, 0x803D4EA0, 0x803D4DE0, 0x803D4F50)
GAME_ADDR(WPADControlMotor,         FUNC, 0x803D50C0, 0x803D5000, 0x803D5170)
GAME_ADDR(WPADEnableMotor,          FUNC, 0x803D518C, 0x803D50CC, 0x803D523C)
GAME_ADDR(WPADIsMotorEnabled,       FUNC, 0x803D51C0, 0x803D5100, 0x803D5270)
GAME_ADDR(WPADRead,                 FUNC, 0x803D5488, 0x803D53C8, 0x803D5538)
GAME_ADDR(WPADIsSpeakerEnabled,     FUNC, 0x803D58E0, 0x803D5820, 0x803D5990)
GAME_ADDR(WPADControlSpeaker,       FUNC, 0x803D5924, 0x803D5864, 0x803D59D4)
GAME_ADDR(WPADGetSpeakerVolume,     FUNC, 0x803D6F40, 0x803D6E80, 0x803D6FF0)
GAME_ADDR(WPADCanSendStreamData,    FUNC, 0x803D70FC, 0x803D703C, 0x803D71AC)
GAME_ADDR(WPADSendStreamData,       FUNC, 0x803D7180, 0x803D70C0, 0x803D7230)
GAME_ADDR(WPADIsDpdEnabled,         FUNC, 0x803D73C4, 0x803D7304, 0x803D7474)
GAME_ADDR(WPADControlDpd,           FUNC, 0x803D7498, 0x803D73D8, 0x803D7548)
GAME_ADDR(WPADControlExtension,     FUNC, 0x803D8518, 0x803D8458, 0x803D85C8)   // switches an extension's mode (MotionPlus, BLC) and calls back when done
GAME_ADDR(KPADReadCore,             FUNC, 0x80574558, 0x80574498, 0x80574608)   // inner read routine behind the KPAD read calls (KPADReadEx-style)
GAME_ADDR(FrameRateTarget,          CODE, 0x800887D8, 0x800887D8, 0x80088808)   // loads the frame-rate goal into r0 (li r0,30); patched to the 30/60 setting
GAME_ADDR(ProbeStageTimer,          CODE, 0x800A68D0, 0x800A68D0, 0x800A6940)   // probe slot 0: r3 is the address of the stage timer record
GAME_ADDR(ProbeRingsAdd,            CODE, 0x800A723C, 0x800A723C, 0x800A72AC)   // probe slot 1 on a ring gain: r3 is the address of the ring count
GAME_ADDR(ProbeRingsSub,            CODE, 0x800A72B8, 0x800A72B8, 0x800A7328)   // probe slot 1 on a ring loss: r3 is the address of the ring count
GAME_ADDR(ProbeScoreAdd,            CODE, 0x800A6860, 0x800A6860, 0x800A68D0)   // probe slot 2 when points come in: r3 is the address of the score record
GAME_ADDR(ProbeSoulAdd,             CODE, 0x800A716C, 0x800A716C, 0x800A71DC)   // probe slot 3 as the Soul gauge rises: r3 is the address of its record
GAME_ADDR(ProbeSoulSub,             CODE, 0x800A71B4, 0x800A71B4, 0x800A7224)   // probe slot 3 as the Soul gauge falls: r3 is the address of its record
GAME_ADDR(PlayerPtr,                DATA, 0x8072BFBC, 0x8072BEFC, 0x8072C07C)   // points at Sonic in ordinary stages; x/y/z floats at +380/+384/+388
GAME_ADDR(PlayerObjPtr,             DATA, 0x80803E10, 0x80803D50, 0x80803ED0)   // points at the player object; x/y/z floats at +2050/+2054/+2058
GAME_ADDR(KPADState,                DATA, 0x80781580, 0x807814C0, 0x80781640)   // per-channel KPAD records of 1472 bytes; u16 button bits at +2
GAME_ADDR(TimeScale,                DATA, 0x807FEEE4, 0x807FEE24, 0x807FEFA4)   // f32 multiplier for each game step, 1.0 at normal speed
GAME_ADDR(CriFrameCounter,          DATA, 0x80753EFC, 0x80753E3C, 0x80753FBC)   // frame counter of the CRI middleware, counted per vsync
GAME_ADDR(GameLongjmp,              FUNC, 0x80363514, 0x00000000, 0x00000000)   // found by its code with tools/code_patterns.py
GAME_ADDR(GameSetjmp,               FUNC, 0x80363410, 0x00000000, 0x00000000)   // found by its code with tools/code_patterns.py
