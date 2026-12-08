# Star Trek: Strategic Operations Simulator — C64 -> Linux ports
#
#   make        normal build   (-O2, with symbols for debugging)
#   make mini   small build    (-Os -flto -s, ~40% smaller; overwrites the
#                               normal binaries - run `make clean` first to
#                               switch back)
#   make clean  remove binaries

CC     = gcc
CFLAGS = -O2 -Wall
MINI   = -Os -flto -s

LIBS   = -lncurses
GLIBS  = -lncurses -lpthread -lm

all: star_trek-tui star_trek-gfx

star_trek-tui: star_trek-tui.c
	$(CC) $(CFLAGS) -o $@ $< $(LIBS)

star_trek-gfx: star_trek-gfx.c
	$(CC) $(CFLAGS) -o $@ $< $(GLIBS)

mini:
	$(CC) $(MINI) -o star_trek-tui star_trek-tui.c $(LIBS)
	$(CC) $(MINI) -o star_trek-gfx star_trek-gfx.c $(GLIBS)

clean:
	rm -f star_trek-tui star_trek-gfx

.PHONY: all mini clean