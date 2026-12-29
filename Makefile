# Build the PS5 payload and host-side tests.
#
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk   (see scripts/build_sdk.sh)
#   make                 -> framegen.elf
#   make host-test       -> build/test_framegen (runs on the host)
#   make send PS5_HOST=192.168.x.x  -> push framegen.elf to elfldr (port 9021)
#
PS5_HOST ?= ps5
PS5_PORT ?= 9021
HOST_CC  ?= cc

ifeq ($(PS5_PAYLOAD_SDK),)
    ifneq ($(MAKECMDGOALS),clean)
        ifneq ($(MAKECMDGOALS),host-test)
            ifneq ($(MAKECMDGOALS),test)
                $(error PS5_PAYLOAD_SDK is undefined (run scripts/build_sdk.sh or export it))
            endif
        endif
    endif
else
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
endif

MODE ?= selftest
ifeq ($(MODE),selftest)
ELF := framegen.elf
else
ELF := framegen-$(MODE).elf
endif
CFLAGS := -Wall -Wextra -Werror -O2 -g -Isrc -Isrc/core -Isrc/ps5
CFLAGS += -DFG_DEFAULT_MODE=\"$(MODE)\"
CORE_SRC := src/core/framegen.c src/core/pacing.c src/core/perf.c \
            src/core/scene.c src/core/tilemap.c
PS5_SRC := src/ps5/main.c src/ps5/log.c src/ps5/sysprobe.c src/ps5/videoout.c
PS5_LIBS := -lSceVideoOut -lSceSystemService

HOST_CFLAGS := -O2 -std=c11 -Wall -Wextra -Werror -Isrc -Isrc/core

all: $(ELF)

$(ELF): $(CORE_SRC) $(PS5_SRC)
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(PS5_SRC) $(PS5_LIBS)

host-test: build/test_framegen
	./build/test_framegen

test: host-test

build/test_framegen: tests/test_main.c $(CORE_SRC)
	@mkdir -p build
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/test_main.c $(CORE_SRC) -lm

send: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

clean:
	rm -f framegen.elf framegen-demo.elf framegen-probe.elf framegen-hook.elf build/test_framegen
	rmdir build 2>/dev/null || true

variants:
	$(MAKE) MODE=selftest
	$(MAKE) MODE=demo
	$(MAKE) MODE=probe
	$(MAKE) MODE=hook

.PHONY: all host-test test send clean variants
