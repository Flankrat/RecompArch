// SPDX-License-Identifier: GPL-3.0-or-later
// The Wii SDK's __VIRetraceHandler in its three builds, for native_vi.cpp (cpu/code_shape.h). What
// varies: the bl targets, the library's block, its jump table and its dimming state's address
// (lis/addi pairs) and the small-data offsets. 3: Brawl, Super Paper Mario, Zero Gravity;
// 2: Donkey Kong Country Returns, Kirby's Epic Yarn, Skyward Sword, Xenoblade, Angry Birds
// Trilogy; 7 (below): Excite Truck.

constexpr CodeShape kRetraceWii3(516,
    "4b 6h 9h 44b 46b 47h 62b 63h 69b 71b 73h 76h 77b 79b 80h 83h 86h 100h 106h 108-109h 112h 125h 142-143h 158b "
    "159h 161h 165-168h 172h 177-180h 186h 187-188b 192b 193h 198b 199h 200b 201h 202n 204h 206h 215b 216h 222b "
    "225b 229h 237h 241h 244h 247h 249h 258h 262h 265h 268h 270-273h 278h 306b 308b 310b 312b 314b 316b 318b 320b "
    "321h 323-324h 328-329h 333b 334-335h 338h 339b 341b 343b 344h 350b 354-355h 367h 370h 376h 379h 383h "
    "385-386h 389h 393h 395h 397-398h 402-404h 407b 409-414h 417h 420-421h 425h 427-431h 435-436h 442b 446-448h "
    "454b 459-462h 465h 468-469h 472b 474-476h 479h 481h 482b 485-486h 497-501h 503h 505h 508-509h 511b", 0x9db718abe7b3c476, 0xde8086c536dbb436);
constexpr CodeShape kRetraceWii2(515,
    "4b 6h 9h 44b 46b 47h 63b 64h 70b 72b 74h 77h 78b 80b 81h 84h 87h 102h 108h 110-111h 114h 127h 144-145h 160b "
    "161h 163h 167-170h 174h 179-182h 188h 189-190b 194b 195h 200b 201h 202b 203h 204n 206h 208h 217b 218h 224b "
    "227b 230h 237h 241h 244h 247h 249h 257h 261h 264h 267h 269-272h 277h 305b 307b 309b 311b 313b 315b 317b 319b "
    "320h 322-323h 327-328h 332b 333-334h 337h 338b 340b 342b 343h 349b 353-354h 366h 369h 375h 378h 382h "
    "384-385h 388h 392h 394h 396-397h 401-403h 406b 408-413h 416h 419-420h 424h 426-430h 434-435h 441b 445-447h "
    "453b 458-461h 464h 467-468h 471b 473-475h 478h 480h 481b 483h 485h 496-500h 502h 504h 507-508h 510b", 0x31589ec9016cb192, 0x00b2064308a8b26e);

// 7: an early Wii SDK build (Excite Truck, 467 words): the same steps as 2 and 3, its block
// laid out smaller (the HorVer copy at +120, the idle flags at +208), seven queued-setting
// helpers, fixed screen saver times (no dimming setting) and no separate current limit
constexpr CodeShape kRetraceWii7(467,
    "4b 6h 9h 44b 46b 47h 62b 63h 69b 71b 73h 76h 77b 79b 80h 83h 86h 100h 106h 108-109h 112h 125h 142-143h 158b "
    "159h 161h 165-168h 172h 177-180h 186h 187-188b 192b 193h 198b 199h 200b 201h 204h 206h 215b 216h 222b 225b "
    "232-233h 238-239h 241-244h 249h 275b 277b 279b 281b 283b 285b 287b 288h 290-291h 295-296h 300b 301-302h 305h "
    "306b 308b 310b 311h 317b 321-322h 334h 337h 343h 346h 350h 352-353h 356h 360h 362h 364-365h 369-371h 374b "
    "376-379h 382h 385-386h 390h 392-394h 398-399h 405b 409-410h 416b 420-422h 425h 428-429h 432b 434-436h 439h "
    "441h 442b 445-446h 457-460h 462b", 0x8d04be71d46c0150, 0x06bc4971ded3a25e);
