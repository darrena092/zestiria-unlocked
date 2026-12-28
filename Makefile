CC = i686-w64-mingw32-gcc
CFLAGS = -O2 -Wall -Wextra -std=c11 -msse2 -D_WIN32_WINNT=0x0600 -DWIN32_LEAN_AND_MEAN
LDFLAGS = -shared -static-libgcc -Wl,--enable-stdcall-fixup -Wl,--kill-at
LIBS = -lpsapi -lwinmm -luser32

SRC = dllmain.c xinput_proxy.c common.c config.c memory.c fps.c cutscene_anim.c character_step.c options_menu.c ultrawide.c enhancements.c dualsense.c dualsense_parse.c steam_pad_info.c sdl_bridge.c pad_scheme.c glyphs.c autotest.c
DEF = xinput1_3.def
TARGET = xinput1_3.dll

GAME_DIR ?= $(HOME)/.local/share/Steam/steamapps/common/Tales of Zestiria

.PHONY: all clean test install

all: $(TARGET)

$(TARGET): $(SRC) $(DEF) common.h config.h memory.h fps.h cutscene_anim.h character_step.h options_menu.h ultrawide.h enhancements.h dualsense.h dualsense_parse.h steam_pad_info.h active_input.h sdl_bridge.h pad_scheme.h glyphs.h autotest.h
	$(CC) $(CFLAGS) -o $(TARGET) $(SRC) $(DEF) $(LDFLAGS) $(LIBS)

# Copy the DLL and the PlayStation prompt textures next to the game's exe. The DLL is swapped in with mv,
# so a game that is running keeps the file it loaded.
install: $(TARGET)
	test -f "$(GAME_DIR)/Tales of Zestiria.exe"
	cp $(TARGET) "$(GAME_DIR)/$(TARGET).new"
	mv -f "$(GAME_DIR)/$(TARGET).new" "$(GAME_DIR)/$(TARGET)"
	mkdir -p "$(GAME_DIR)/glyphs"
	cp glyphs/*.png "$(GAME_DIR)/glyphs/"

# Native unit tests for the platform-independent parsers
HOST_CC = gcc
TEST_BIN = tests/bin/test_dualsense_parse
TEST_SRC = tests/test_dualsense_parse.c dualsense_parse.c steam_pad_info.c

test: $(TEST_BIN)
	./$(TEST_BIN)

$(TEST_BIN): $(TEST_SRC) dualsense_parse.h steam_pad_info.h
	mkdir -p tests/bin
	$(HOST_CC) -O1 -g -Wall -Wextra -std=c11 -fsanitize=undefined -fno-sanitize-recover=all -o $@ $(TEST_SRC)

clean:
	rm -f $(TARGET) $(TEST_BIN)
