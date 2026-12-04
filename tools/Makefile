# Build and test the C tdaw-random.  Plain cc, C11, libc and libm only.
CC ?= cc
CFLAGS ?= -O2
WARN = -std=c11 -Wall -Wextra -Werror
LDLIBS = -lm
SRC = tdaw-random.c tdaw-project.c tdaw-compose.c
HDR = tdaw-random.h
PROG = tdaw-random-c
SAN = tdaw-random-c-san

all: $(PROG)

# the window: also needs SDL2 and SDL2_ttf (its texts are cut to fit on purpose: no truncation warning)
gui: $(PROG) tdaw-random-gui

tdaw-random-gui: tdaw-random-gui.c
	$(CC) $(CFLAGS) $(WARN) -Wno-format-truncation $$(pkg-config --cflags sdl2 SDL2_ttf) -o $@ $< $$(pkg-config --libs sdl2 SDL2_ttf)

$(PROG): $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(WARN) -o $@ $(SRC) $(LDLIBS)

$(SAN): $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(WARN) -g -fsanitize=address,undefined -fno-omit-frame-pointer -o $@ $(SRC) $(LDLIBS)

test: $(PROG) $(SAN)
	./test-tdaw-random-c.sh

# the window's checks, without a screen: one song through its own path, and one drawn frame
test-gui: gui
	./tdaw-random-gui --selftest
	SDL_VIDEODRIVER=dummy ./tdaw-random-gui --shot .test-tmp.gui.bmp .test-tmp.gui && test -s .test-tmp.gui.bmp

clean:
	rm -f $(PROG) $(SAN) tdaw-random-gui
	rm -rf .test-tmp.*

.PHONY: all gui test test-gui clean
