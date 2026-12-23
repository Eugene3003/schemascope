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

PYTHON ?= python3
CASES  ?= 500

random: $(BIN)
	$(PYTHON) tests/random_migrations.py ./$(BIN) $(CASES)

# libFuzzer comes with clang. Other compilers can build tests/fuzz/fuzz.c
# with -DSTANDALONE and give it files to mutate.
FUZZ_CC    ?= clang
FUZZ_TIME  ?= 60
FUZZ_FLAGS  = -std=c11 -g -O1 -fsanitize=fuzzer,address,undefined \
              -fno-sanitize-recover=all

fuzz: tests/fuzz/fuzz.c $(SOURCES) $(wildcard src/*.h)
	$(FUZZ_CC) $(FUZZ_FLAGS) -Isrc -o fuzz-target tests/fuzz/fuzz.c \
	    $(filter-out src/main.c,$(SOURCES)) $(LDLIBS)
	mkdir -p fuzz-corpus
	cp tests/*.sql tests/fuzz/corpus/*.sql fuzz-corpus
	./fuzz-target -max_total_time=$(FUZZ_TIME) -max_len=8192 -close_fd_mask=3 \
	    -dict=tests/fuzz/sql.dict fuzz-corpus

clean:
	rm -rf $(BIN) fuzz-target fuzz-corpus

.PHONY: test random fuzz clean
