CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -g -Wall -Wextra -Wno-unused-parameter -Ivendor -Isrc
LDFLAGS ?=
LDLIBS  ?= -lncursesw
BIN      = chtui
SRC      = $(sort $(wildcard src/*.c))
OBJ      = $(SRC:.c=.o)
DEP      = $(OBJ:.o=.d)

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

src/%.o: src/%.c
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

selftest: $(BIN)
	./$(BIN) --selftest

clean:
	rm -f $(OBJ) $(DEP) $(BIN)

.PHONY: all selftest clean

-include $(DEP)