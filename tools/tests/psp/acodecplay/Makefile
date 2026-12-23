# SPDX-License-Identifier: GPL-3.0-or-later
# RecompArch test program acodecplay (psp/audiocodec): build with the pspdev toolkit (PSPSDK's build.mak): make
TARGET = acodecplay
OBJS = acodecplay.o

CFLAGS = -O2 -Wall
ASFLAGS = $(CFLAGS)
LIBS = -lpspaudiocodec -lpsputility

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = RecompArch audio codec test

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
