# SPDX-License-Identifier: GPL-3.0-or-later
TARGET = kzodg_midcopy
OBJS = main.o
CFLAGS = -O2 -G0 -Wall -Wextra -Werror
LIBS = -lpspgu -lpspge -lpspdisplay -lpsppower
EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = KZODG mid-frame copy test
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
