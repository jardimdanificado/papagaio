# papagaio — Lua pattern-matching / text-processing module
# ========================================================
#
# Targets:
#   make            build papagaio.so (default Lua 5.4)
#   make LUA=luajit build for LuaJIT
#   make test       build + run teste.lua
#   make install    copy .so to LUA_LIBDIR (user-local by default)
#   make clean      remove build artifacts
#   make header     generate standalone dist/papagaio.h
#
CC         ?= cc
AR         ?= ar
RANLIB     ?= ranlib
WINDRES    ?= windres
PYTHON     ?= python3

# ── Platform ────────────────────────────────────────────────────────────
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  SHARED_FLAGS = -shared -fPIC -undefined dynamic_lookup
  SO_EXT       = .so
  EXE_EXT       =
else ifneq (,$(findstring MINGW,$(UNAME_S)))
  SHARED_FLAGS = -shared -fPIC
  SO_EXT       = .dll
  EXE_EXT       = .exe
else ifneq (,$(findstring MSYS,$(UNAME_S)))
  SHARED_FLAGS = -shared -fPIC
  SO_EXT       = .dll
  EXE_EXT       = .exe
else
  SHARED_FLAGS = -shared -fPIC
  SO_EXT       = .so
  EXE_EXT       =
endif

PAP_VERSION = $(shell grep '"version":' package.json | cut -d '"' -f 4)
CFLAGS  ?= -O2 -Wall -Wextra -std=gnu11 -D_CRT_SECURE_NO_WARNINGS -D_GNU_SOURCE -DCONFIG_VERSION=\"$(PAP_VERSION)\"
ifneq (,$(findstring MINGW,$(UNAME_S))$(findstring MSYS,$(UNAME_S)))
  LDFLAGS = 
else ifeq ($(UNAME_S),Darwin)
  LDFLAGS =
else
  LDFLAGS =
  LDFLAGS += -ldl -rdynamic
endif

TARGET_SO = papagaio$(SO_EXT)
TARGET_A  = libpapagaio.a
TARGET_BIN = papagaio$(EXE_EXT)
INTEGERS = integers$(SO_EXT)
INT_DIR = extensions/integers
SRC       = src/papagaio.c
OBJ       = $(SRC:.c=.o)
HEADER    = dist/papagaio.h

LUA_BIN    ?= lua
PREFIX     ?= $(HOME)/.local
BINDIR     ?= $(PREFIX)/bin
LUA_LIBDIR ?= $(PREFIX)/lib/lua/5.4
LIBDIR     ?= $(PREFIX)/lib
INCDIR     ?= $(PREFIX)/include

# ── Targets ─────────────────────────────────────────────────────────────
.PHONY: all clean test install static integers test_integers header test_header

all: $(TARGET_SO) $(TARGET_A) $(TARGET_BIN)

%.o: %.c src/papagaio.h
	$(CC) -c $(CFLAGS) -fPIC -o $@ $<

$(TARGET_SO): $(OBJ)
	$(CC) $(SHARED_FLAGS) -o $@ $(OBJ) $(LDFLAGS)

$(TARGET_A): $(OBJ)
	$(AR) rcs $@ $(OBJ)
	$(RANLIB) $@

$(TARGET_BIN): src/main.c $(TARGET_A)
	$(CC) $(CFLAGS) -o $@ src/main.c $(TARGET_A) $(LDFLAGS)

static: $(TARGET_A)

header: $(HEADER)

$(HEADER): src/papagaio.h $(SRC) scripts/generate-header.py
	$(PYTHON) scripts/generate-header.py src/papagaio.h $(SRC) $@

test_header: header
	$(PYTHON) tests/test_header.py --cc '$(CC)' $(HEADER)

integers: $(INTEGERS)

$(INTEGERS): $(INT_DIR)/integers.c $(INT_DIR)/plugin.c $(INT_DIR)/integers.h src/papagaio.h
	$(CC) $(CFLAGS) -Isrc $(SHARED_FLAGS) -o $@ $(INT_DIR)/integers.c $(INT_DIR)/plugin.c

test_integers: $(TARGET_BIN) $(INTEGERS)
	sh tests/test_integers.sh ./$(TARGET_BIN) ./$(INTEGERS)

test: test_c test_node

test_c: $(TARGET_A) $(TARGET_BIN) test_integers test_header
	$(CC) $(CFLAGS) -o tests/test_bin tests/test.c $(TARGET_A) $(LDFLAGS)
	@echo "=== Starting Papagaio C Tests ==="
	./tests/test_bin
	$(CC) $(CFLAGS) -o tests/test_strict_bin tests/test_strict.c $(TARGET_A) $(LDFLAGS)
	@echo "=== Starting Papagaio Strict Mode Tests ==="
	./tests/test_strict_bin
	$(CC) $(CFLAGS) -o tests/test_scope_bin tests/test_scope.c $(TARGET_A) $(LDFLAGS)
	@echo "=== Starting Papagaio Scope Tests ==="
	./tests/test_scope_bin
	@echo "=== Starting Papagaio Strict CLI Tests ==="
	./tests/test_strict.sh ./$(TARGET_BIN)

test_node: wasm
	@if command -v node > /dev/null 2>&1; then \
		echo "=== Starting Papagaio Node.js Tests ==="; \
		node tests/test.js; \
	else \
		echo "Node.js not found, skipping Node tests."; \
	fi

test_valgrind: $(TARGET_A)
	$(CC) $(CFLAGS) -o tests/test_bin tests/test.c $(TARGET_A) $(LDFLAGS)
	@echo "=== Running Papagaio C Tests with Valgrind ==="
	valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1 ./tests/test_bin
	$(CC) $(CFLAGS) -o tests/test_priority_bin tests/test_priority.c $(TARGET_A) $(LDFLAGS)
	@echo "=== Running Papagaio Priority Tests with Valgrind ==="
	valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1 ./tests/test_priority_bin

bench: $(TARGET_BIN) wasm
	@echo "=== Running Benchmark (Native C) ==="
	@bash -c "time ./papagaio tests/benchmark.pap > /dev/null"
	@echo "=== Running Benchmark (Node.js WASM) ==="
	@bash -c "time ./src/cli.js tests/benchmark.pap > /dev/null"

install: $(TARGET_SO) $(TARGET_A) $(TARGET_BIN)
	install -d $(BINDIR)
	install -m 755 $(TARGET_BIN) $(BINDIR)/$(TARGET_BIN)
	install -d $(LUA_LIBDIR)
	install -m 755 $(TARGET_SO) $(LUA_LIBDIR)/$(TARGET_SO)
	install -d $(LIBDIR)
	install -m 644 $(TARGET_A) $(LIBDIR)/$(TARGET_A)
	install -d $(INCDIR)
	install -m 644 src/papagaio.h $(INCDIR)/papagaio.h
	@echo "Installed papagaio to $(PREFIX)/"


clean:
	rm -f $(TARGET_SO) $(TARGET_A) $(TARGET_BIN) $(OBJ) $(INTEGERS)
	rm -rf dist/

wasm: src/papagaio.c src/papagaio.h
	mkdir -p dist/wasm
	emcc -O3 $(CFLAGS) $(SRC) -o dist/wasm/papagaio_wasm.js \
		-s WASM=1 \
		-s MODULARIZE=1 \
		-s EXPORT_ES6=1 \
		-s SINGLE_FILE=1 \
		-s "EXPORTED_FUNCTIONS=['_papagaio_open', '_papagaio_close', '_papagaio_set_args', '_papagaio_process_text', '_papagaio_last_error', '_papagaio_register_command', '_papagaio_register_modifier', '_malloc', '_free']" \
		-s "EXPORTED_RUNTIME_METHODS=['ccall', 'cwrap', 'getValue', 'setValue', 'UTF8ToString', 'stringToUTF8', 'lengthBytesUTF8', 'addFunction', 'removeFunction']" \
		-s ALLOW_MEMORY_GROWTH=1 \
		-s ALLOW_TABLE_GROWTH=1 \
		-s ENVIRONMENT='web,node' \
		-s NODEJS_CATCH_EXIT=0 \
		-s NODEJS_CATCH_REJECTION=0
	cp src/papagaio.js dist/wasm/papagaio.js
