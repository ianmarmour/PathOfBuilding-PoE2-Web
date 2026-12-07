# Native build of the browser VM, for running upstream's test suite.
#   make -C web/tests            # builds build/lua (and build/lua-assert)
#   web/tests/run-specs.sh       # runs spec/System with it
VM := ../vm
SRCS := $(wildcard $(VM)/*.c) native/lua.c
HDRS := $(wildcard $(VM)/*.h) $(wildcard $(VM)/luautf8/*.h)
CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra
DEFS := -DLUA_USE_LINUX -I$(VM)
LIBS := -lm -ldl

all: build/lua build/lua-assert

build/lua: $(SRCS) $(HDRS) $(VM)/luautf8/lutf8lib.c
	@mkdir -p build
	$(CC) $(CFLAGS) $(DEFS) -o $@ $(SRCS) $(LIBS)

# with Lua's internal assertions and API checks
build/lua-assert: $(SRCS) $(HDRS) $(VM)/luautf8/lutf8lib.c
	@mkdir -p build
	$(CC) -O0 -g -DLUAI_ASSERT -DLUA_USE_APICHECK $(DEFS) -o $@ $(SRCS) $(LIBS)

clean:
	rm -rf build

.PHONY: all clean
