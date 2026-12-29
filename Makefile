# PSPURP menu: kernel PRX for PRO / ARK-4 (built on the build host: ./build.sh)
TARGET = pspurp_menu
OBJS = src/main.o src/xmem.o src/exception_asm.o src/ui.o src/pspurp_ctl_edit.o src/font8x8.o src/icons.o src/exports.o src/pspurp_remote.o src/pspurp_controls.o src/pspurp_journal.o src/cardio.o

BUILD_PRX = 1
USE_KERNEL_LIBS = 1
USE_KERNEL_LIBC = 1
PSP_FW_VERSION = 660

CFLAGS = $(CFLAGS_EXTRA) -DPCTL_FILE_MAX=8192 -Os -G0 -Wall -Wextra -Wno-unused-parameter -fno-builtin -fno-pic -mno-gpopt -std=gnu99
ASFLAGS = $(CFLAGS)
LDFLAGS = -nostartfiles -Wl,--wrap=sceIoOpen,--wrap=sceIoClose,--wrap=sceIoWrite,--wrap=sceIoRemove,--wrap=sceIoRename,--wrap=sceIoMkdir,--wrap=sceIoRmdir
# sysmem_kernel_660 first: its sceKernelGetModel has the 6.60 NID
LIBS = -lpspusb_driver -lpspsystemctrl_kernel -lpspsysmem_kernel_660 -lpspmodulemgr_kernel_660 -lpsploadcore_kernel_660 -lpspctrl_driver -lpspdisplay_driver \
       -lpsppower_driver -lpsprtc_driver

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak

src/exports.c: src/exports.exp
	psp-build-exports -b $< > $@
