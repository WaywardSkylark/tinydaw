# Build and test the C tdaw-random.  Plain cc, C11, libc and libm only.
CC ?= cc
CFLAGS ?= -O2
WARN = -std=c11 -Wall -Wextra -Werror
LDLIBS = -lm
PROG = tdaw-random-c
SAN = tdaw-random-c-san

all: $(PROG)

$(PROG): tdaw-random.c
	$(CC) $(CFLAGS) $(WARN) -o $@ $< $(LDLIBS)

$(SAN): tdaw-random.c
	$(CC) $(CFLAGS) $(WARN) -g -fsanitize=address,undefined -fno-omit-frame-pointer -o $@ $< $(LDLIBS)

test: $(PROG) $(SAN)
	./test-tdaw-random-c.sh

clean:
	rm -f $(PROG) $(SAN)
	rm -rf .test-tmp.*

.PHONY: all test clean
