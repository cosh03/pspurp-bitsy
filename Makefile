# Bitsy player for the PSP (pspdev toolchain: export PSPDEV, PATH=$PSPDEV/bin:$PATH; then make)
TARGET = bitsy
OBJS = src/bitsy.o psp/main.o psp/audio.o psp/psp_exec.o psp/lastrun.o psp/pspurp_flip.o psp/pspurp_controls.o

OPT ?= -O2 -g
VERSION ?= dev
CFLAGS = $(OPT) -G0 -Wall -Wno-unused -Wno-misleading-indentation -std=gnu99 -MMD -MP -DBITSY_PSP_VERSION=\"$(VERSION)\" $(EXTRA_CFLAGS)
# make SUSPEND_TEST=1: debug build with L+R+Select = simulated sleep/resume (never ship it)
ifeq ($(SUSPEND_TEST),1)
CFLAGS += -DBITSY_SUSPEND_TEST
endif
ASFLAGS = $(CFLAGS)

# Import-table fix (same as our EasyRPG / FAKE-08 ports): pull these ThreadMan/Utils stubs in the
# FIRST link pass so each library's stubs stay contiguous for psp-fixup-imports.
# tools/check-imports.py verifies the result.
LDFLAGS = -Wl,-u,sceKernelCreateLwMutex,-u,sceKernelDeleteLwMutex,-u,sceKernelLockLwMutex,-u,sceKernelUnlockLwMutex \
          -Wl,-u,sceKernelTryLockLwMutex,-u,sceKernelReferLwMutexStatusByID \
          -Wl,-u,sceKernelReferSemaStatus,-u,sceKernelReferThreadStatus,-u,sceKernelDeleteThread,-u,sceKernelExitThread \
          -Wl,-u,sceKernelDeleteMsgPipe,-u,sceKernelSendMsgPipe,-u,sceKernelTrySendMsgPipe \
          -Wl,-u,sceKernelReceiveMsgPipe,-u,sceKernelTryReceiveMsgPipe,-u,sceKernelReferMsgPipeStatus \
          -Wl,-u,sceKernelUtilsMt19937Init,-u,sceKernelUtilsMt19937UInt,-u,sceKernelLibcGettimeofday \
          -Wl,-u,sceUtilityGetSystemParamInt \
          -Wl,--wrap=exit,--wrap=abort
LIBS = -lpspgu -lpspctrl -lpsppower -lpspdebug -lpspmp3 -lpsputility -lpspaudio -lm

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE ?= In the Pines
PSP_EBOOT_ICON ?= NULL
PSP_FW_VERSION = 500
BUILD_PRX = 0

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

-include $(OBJS:.o=.d)

