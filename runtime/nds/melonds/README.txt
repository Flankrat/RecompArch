The Nintendo DS part of melonDS, by the melonDS team: https://github.com/melonDS-emu/melonDS
Commit 068ef39083b4983819ee4ee25c748ff4be59f049, folder src/. GPL-3.0-or-later (LICENSE); fatfs/, blip-buf/ and freebios/ have
licences of their own, in their folders. FreeBIOS_Data.h is freebios/ assembled.

Files are as they are there, unless their first lines say "Modified for RecompArch". Left out: everything for the Nintendo
DSi, the encryption of cartridges, the wireless calibration of a real console, flash cartridges, cartridges with NAND
saves, the table of games' save types, the SD card driver for homebrew, the "SNES Gaussian" sound option, the run-time compilers, the OpenGL renderers, the network code and the front end.
NDSCart/BTSerialPeer.*, CarNavi.* and CartRetailNavi.*, and the timer for a cartridge in NDSCart.*, are not in melonDS itself: they come from
the fork github.com/Flankrat/melonDS (branch kuruma-de-ds, commit 57516c68408bd6d1b53352c44471030c25197de3, GPL-3.0-or-later), which the
owner of RecompArch made for one game, Kuruma de DS. That fork builds on Davey-Hughes's keyboard work for melonDS (its pull request 2755).

melonDS's authors have nothing to do with RecompArch and don't support it: please don't send them our problems.
