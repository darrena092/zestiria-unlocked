CC = i686-w64-mingw32-gcc
CFLAGS = -O2 -Wall -Wextra -std=c11 -msse2 -D_WIN32_WINNT=0x0600 -DWIN32_LEAN_AND_MEAN
LDFLAGS = -shared -static-libgcc -Wl,--enable-stdcall-fixup -Wl,--kill-at
LIBS = -lpsapi -lwinmm -luser32

SRC = dllmain.c xinput_proxy.c common.c config.c memory.c fps.c ultrawide.c enhancements.c autotest.c
DEF = xinput1_3.def
TARGET = xinput1_3.dll

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC) $(DEF) common.h config.h memory.h fps.h ultrawide.h enhancements.h autotest.h
	$(CC) $(CFLAGS) -o $(TARGET) $(SRC) $(DEF) $(LDFLAGS) $(LIBS)

clean:
	rm -f $(TARGET)
