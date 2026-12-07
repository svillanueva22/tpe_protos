.PHONY: all clean test debug smoke stress

CC      = gcc
# Build de entrega: optimizado y sin símbolos de debug. `make debug` cambia OPTFLAGS por
# -g -O0 y agrega los sanitizers vía EXTRA_CFLAGS (ver más abajo).
OPTFLAGS     = -O2
EXTRA_CFLAGS =
CFLAGS  = -std=c11 -Wall -Wextra -pedantic $(OPTFLAGS) -D_POSIX_C_SOURCE=200112L -pthread $(EXTRA_CFLAGS)
LDFLAGS = -pthread $(EXTRA_CFLAGS)
BUILD   = build
# SUFFIX vale "-debug" en `make debug`, para no pisar los binarios normales.
SUFFIX  =

INCLUDES = -Isrc/lib -Isrc/server -Isrc/socks5 -Isrc/mgmt -Isrc/utils

# ── Fuentes ──────────────────────────────────────────────────────────

LIB_SRCS = \
    src/lib/buffer.c       \
    src/lib/netutils.c     \
    src/lib/parser.c       \
    src/lib/parser_utils.c \
    src/lib/selector.c     \
    src/lib/stm.c

SERVER_SRCS = \
    src/server/main.c      \
    src/server/args.c      \
    src/server/users.c     \
    src/server/metrics.c   \
    src/server/config.c    \
    src/server/accesslog.c

SOCKS5_SRCS = \
    src/socks5/socks5nio.c   \
    src/socks5/hello.c       \
    src/socks5/auth.c        \
    src/socks5/request.c     \
    src/socks5/resolv.c      \
    src/socks5/connecting.c  \
    src/socks5/copy.c        \
    src/socks5/pop3_sniffer.c

MGMT_SRCS = \
    src/mgmt/mgmt.c       \
    src/mgmt/mgmt_parse.c

UTILS_SRCS = \
    src/utils/logger.c \
    src/utils/util.c

ALL_SRCS = $(LIB_SRCS) $(SERVER_SRCS) $(SOCKS5_SRCS) $(MGMT_SRCS) $(UTILS_SRCS)
ALL_OBJS = $(patsubst src/%.c,$(BUILD)/%.o,$(ALL_SRCS))

# Cliente de management: todo lo que haya en src-client/ + utils bloqueantes de clase.
CLIENT_SRCS       = $(wildcard src-client/*.c)
CLIENT_OBJS       = $(patsubst src-client/%.c,$(BUILD)/client/%.o,$(CLIENT_SRCS))
CLIENT_UTILS_SRCS = \
    src/utils/logger.c        \
    src/utils/util.c          \
    src/utils/tcpClientUtil.c
CLIENT_UTILS_OBJS = $(patsubst src/%.c,$(BUILD)/%.o,$(CLIENT_UTILS_SRCS))

# ── Targets principales ───────────────────────────────────────────────

all: socks5d$(SUFFIX) mgmt-client$(SUFFIX)

socks5d$(SUFFIX): $(ALL_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

ifeq ($(strip $(CLIENT_SRCS)),)
mgmt-client$(SUFFIX):
	@echo "mgmt-client: pendiente (src-client/ todavía no tiene fuentes)"
else
mgmt-client$(SUFFIX): $(CLIENT_OBJS) $(CLIENT_UTILS_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^
endif

# `make debug`: igual que `all` pero con ASan/UBSan. Usa otro directorio de objetos y
# otros nombres de binario (socks5d-debug, mgmt-client-debug) para no mezclarlos con
# los normales: las pruebas de stress se hacen SIEMPRE con el build sin sanitizers.
debug:
	$(MAKE) BUILD=$(BUILD)/debug SUFFIX=-debug OPTFLAGS="-g -O0" \
	    EXTRA_CFLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" all

# ── Compilación de objetos ────────────────────────────────────────────
# -MMD -MP genera los .d para que un cambio en un .h recompile lo que lo incluye.

$(BUILD)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -MMD -MP -c -o $@ $<

$(BUILD)/client/%.o: src-client/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -Isrc-client -MMD -MP -c -o $@ $<

-include $(ALL_OBJS:.o=.d) $(CLIENT_OBJS:.o=.d) $(CLIENT_UTILS_OBJS:.o=.d)

# ── Tests (requiere Check: apt install check pkg-config / brew install check) ─────

# pkg-config resuelve rutas y librerías (en macOS con Homebrew no están en el default).
CHECK_CFLAGS := $(shell pkg-config --cflags check 2>/dev/null)
CHECK_LIBS   := $(shell pkg-config --libs check 2>/dev/null)
ifeq ($(strip $(CHECK_LIBS)),)
  # Sin pkg-config: valores por defecto según el sistema.
  ifeq ($(shell uname -s),Darwin)
    CHECK_LIBS = -lcheck -lm -lpthread
  else
    CHECK_LIBS = -lcheck -lsubunit -lrt -lm -lpthread
  endif
endif

TEST_CC = $(CC) $(CFLAGS) $(CHECK_CFLAGS) $(INCLUDES)

TESTS = $(BUILD)/test_buffer $(BUILD)/test_netutils $(BUILD)/test_parser \
        $(BUILD)/test_parser_utils $(BUILD)/test_selector $(BUILD)/test_stm

# Tests de cada parte: cualquier test/<modulo>_test.c se compila y corre solo con
# `make test`, sin tocar el Makefile.
TEST_SRCS = $(wildcard test/*_test.c)
TESTS    += $(patsubst test/%_test.c,$(BUILD)/test/%_test,$(TEST_SRCS))

# Un test de parte se linkea contra todo el servidor menos main.o (que tiene main()).
TEST_OBJS = $(filter-out $(BUILD)/server/main.o,$(ALL_OBJS))

$(BUILD)/test/%_test: test/%_test.c $(TEST_OBJS)
	@mkdir -p $(dir $@)
	$(TEST_CC) -o $@ $^ $(CHECK_LIBS)

# Si un test falla, `make test` termina con error.
test: $(TESTS)
	@for t in $^; do echo "── $$t ──"; $$t || exit 1; done

# buffer_test y selector_test incluyen el .c directamente → compilar solos
$(BUILD)/test_buffer: src/lib/buffer_test.c
	@mkdir -p $(BUILD)
	$(TEST_CC) -o $@ $< $(CHECK_LIBS)

$(BUILD)/test_selector: src/lib/selector_test.c
	@mkdir -p $(BUILD)
	$(TEST_CC) -o $@ $< $(CHECK_LIBS)

# netutils.c usa buffer_*, por eso también se linkea buffer.c
$(BUILD)/test_netutils: src/lib/netutils_test.c src/lib/netutils.c src/lib/buffer.c
	@mkdir -p $(BUILD)
	$(TEST_CC) -o $@ $^ $(CHECK_LIBS)

$(BUILD)/test_parser: src/lib/parser_test.c src/lib/parser.c
	@mkdir -p $(BUILD)
	$(TEST_CC) -o $@ $^ $(CHECK_LIBS)

$(BUILD)/test_parser_utils: src/lib/parser_utils_test.c src/lib/parser.c src/lib/parser_utils.c
	@mkdir -p $(BUILD)
	$(TEST_CC) -o $@ $^ $(CHECK_LIBS)

$(BUILD)/test_stm: src/lib/stm_test.c src/lib/selector.c src/lib/stm.c
	@mkdir -p $(BUILD)
	$(TEST_CC) -o $@ $^ $(CHECK_LIBS)

# ── Limpieza ──────────────────────────────────────────────────────────

clean:
	rm -rf $(BUILD) socks5d mgmt-client socks5d-debug mgmt-client-debug

# ── Pruebas de humo contra un socks5d real (necesitan bash, curl y python3) ───────────
# Levantan el servidor, hablan SOCKS y management por TCP y miden timeouts. Tardan ~30 s.
smoke: all
	bash test/mgmt_smoke.sh
	python3 test/timeouts_smoke.py

# ── Prueba de stress (conexiones concurrentes y degradación de throughput) ───────
# NO corre con `make debug`: los sanitizers cambian memoria y fds (AGENTS.md §9). Tarda
# ~1-2 min; niveles y duración configurables con STRESS_LEVELS/STRESS_DURATION.
stress: all
	python3 test/stress_test.py
