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

$(PROG): $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(WARN) -o $@ $(SRC) $(LDLIBS)

$(SAN): $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(WARN) -g -fsanitize=address,undefined -fno-omit-frame-pointer -o $@ $(SRC) $(LDLIBS)

test: $(PROG) $(SAN)
	./test-tdaw-random-c.sh

clean:
	rm -f $(PROG) $(SAN)
	rm -rf .test-tmp.*

.PHONY: all test clean
