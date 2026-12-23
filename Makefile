CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
LDLIBS   = -lsqlite3
SOURCES  = $(wildcard src/*.c)

ifeq ($(OS),Windows_NT)
  ifeq ($(origin CC),default)
    CC = gcc
  endif
  BIN      = schemascope.exe
  LDFLAGS += -static
  LDLIBS  += -lshell32
else
  BIN      = schemascope
endif

$(BIN): $(SOURCES) $(wildcard src/*.h)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCES) $(LDLIBS)

test: $(BIN)
	sh tests/run.sh ./$(BIN)

clean:
	rm -f $(BIN)

.PHONY: test clean
