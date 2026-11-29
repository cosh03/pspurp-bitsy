# PSPURP chaintest loader (pspdev): make  ->  EBOOT.PBP
TARGET = chaintest
OBJS = main.o ../../psp/psp_exec.o
CFLAGS = -O2 -G0 -Wall -Wno-unused -std=gnu99
ASFLAGS = $(CFLAGS)
LIBS = -lpspctrl -lpsppower -lpspdebug
EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = PSPURP chaintest
PSP_FW_VERSION = 500
BUILD_PRX = 0
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
