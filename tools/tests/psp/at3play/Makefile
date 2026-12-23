# SPDX-License-Identifier: GPL-3.0-or-later
# RecompArch test program at3play (psp/atrac3): build with the pspdev toolkit (PSPSDK's build.mak): make
TARGET = at3play
OBJS = at3play.o

CFLAGS = -O2 -Wall
ASFLAGS = $(CFLAGS)
LIBS = -lpspatrac3 -lpspaudio -lpsputility

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = RecompArch ATRAC test

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
