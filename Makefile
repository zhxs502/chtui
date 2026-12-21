# chtui —— Linux/Android 用 ncursesw，Windows 用 vendor/pdcurses（PDCursesMod WinCon，宽字符+UTF-8）
ifeq ($(OS),Windows_NT)
BIN      = chtui.exe
CC       = gcc
WINDRES  = windres
CFLAGS  ?= -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -DPDC_WIDE -DPDC_FORCE_UTF8 -Ivendor -Isrc -Ivendor/pdcurses
LDFLAGS ?=
LDLIBS  ?= vendor/pdcurses/wincon/pdcurses.a -lwinmm
SRC      = $(sort $(wildcard src/*.c))
OBJ      = $(SRC:.c=.o)
RESOBJ   = src/winres.o
DEP      = $(OBJ:.o=.d)
PDCLIB   = vendor/pdcurses/wincon/pdcurses.a

all: $(BIN)

$(BIN): $(OBJ) $(RESOBJ) $(PDCLIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(RESOBJ) $(LDLIBS)

# 只编译库本身（不走 demos/tests）；清理时不动它
$(PDCLIB):
	$(MAKE) -C vendor/pdcurses/wincon -f Makefile WIDE=Y UTF8=Y libs

src/winres.o: src/winres.rc src/chtui.manifest
	$(WINDRES) -i src/winres.rc -o $@

selftest: $(BIN)
	./$(BIN) --selftest

clean:
	del /Q $(subst /,\,$(OBJ) $(RESOBJ) $(DEP)) $(BIN) 2>nul

else

BIN      = chtui
CC      ?= cc
CFLAGS  ?= -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O2 -g -pthread -Wall -Wextra -Wno-unused-parameter -Ivendor -Isrc
LDFLAGS ?=
LDLIBS  ?= -lncursesw -ltinfo -pthread
SRC      = $(sort $(wildcard src/*.c))
OBJ      = $(SRC:.c=.o)
DEP      = $(OBJ:.o=.d)

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

selftest: $(BIN)
	./$(BIN) --selftest

clean:
	rm -f $(OBJ) $(DEP) $(BIN)

endif

src/%.o: src/%.c
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

.PHONY: all selftest clean

-include $(DEP)
