# tests/crashtest: EBOOT.PBP that crashes 4 s after start (null write), for the menu's crash hook on hardware
TARGET = crashtest
OBJS = main.o
CFLAGS = -O1 -G0 -Wall
LIBS = -lpspdebug -lpspdisplay -lpspge
EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = PSPURP crash test
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
