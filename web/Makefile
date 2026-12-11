# Browser build of Path of Building.
#
#   make -C web            # builds web/dist (wasm modules, runtime, packed program files)
#   make -C web serve      # serves web/dist on http://localhost:8080
#
# Needs Emscripten (emcc on PATH, or EMCC=/path/to/emcc) and Python 3.
EMCC ?= emcc
PYTHON ?= python3
DIST := dist
BUILD := build

VM_SRCS := $(wildcard vm/*.c)
HOST_SRCS := host/sg_main.c host/sg_api.c host/sg_render.c host/sg_font.c \
	host/sg_texture.c host/sg_console.c host/sg_subscript.c host/sg_curl.c \
	host/sg_lzip.c host/sg_sha1.c host/sg_socket.c host/sg_util.c host/codec.c
ZLIB_SRCS := $(addprefix third_party/zlib/,adler32.c compress.c crc32.c deflate.c \
	inffast.c inflate.c inftrees.c trees.c uncompr.c zutil.c)
ZSTD_SRCS := $(wildcard third_party/zstd/common/*.c) $(wildcard third_party/zstd/decompress/*.c)
WEBP_SRCS := $(wildcard third_party/libwebp/src/dec/*.c third_party/libwebp/src/dsp/*.c third_party/libwebp/src/utils/*.c)
CODEC_SRCS := host/codec.c host/codec_wasm.c $(ZSTD_SRCS) $(WEBP_SRCS)

HDRS := $(wildcard vm/*.h) $(wildcard host/*.h) vm/luautf8/lutf8lib.c

OPT ?= -O3
# link-time optimisation: lets the VM's table lookups inline into the
# interpreter loop (a few percent of frame time)
LTO ?= -flto
CFLAGS := $(OPT) $(LTO) -std=gnu11 -D_GNU_SOURCE -Wall -Wno-unused-parameter -DZSTD_DISABLE_ASM -DZSTD_MULTITHREAD=0 \
	-DNDEBUG -Ivm -Ihost -Ithird_party/zlib -Ithird_party/zstd -Ithird_party/stb -Ithird_party/bcdec -Ithird_party/libwebp \
	-fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -sSUPPORT_LONGJMP=wasm

# LDEXTRA=--profiling-funcs keeps function names for browser profiles
LDFLAGS := $(OPT) $(LTO) $(LDEXTRA) -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -sSUPPORT_LONGJMP=wasm \
	-sENVIRONMENT=worker -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createPob \
	-sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=256MB -sMAXIMUM_MEMORY=4GB \
	-sSTACK_SIZE=8MB -sFORCE_FILESYSTEM=1 -lidbfs.js \
	-sEXPORTED_FUNCTIONS=_malloc,_free \
	-sEXPORTED_RUNTIME_METHODS=FS,IDBFS,UTF8ToString,stringToNewUTF8,HEAPU8,HEAP32,HEAPU32,HEAPF32 \
	-sINCOMING_MODULE_JS_API=print,printErr,locateFile,instantiateWasm,noInitialRun,preRun \
	--js-library shell/lib.js

CODEC_LDFLAGS := $(OPT) $(LTO) -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -sSUPPORT_LONGJMP=wasm -sENVIRONMENT=worker -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createCodec \
	-sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=4GB -sFILESYSTEM=0 \
	-sEXPORTED_FUNCTIONS=_malloc,_free \
	-sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP32,HEAPU32,UTF8ToString,stringToNewUTF8

SHELL_FILES := $(wildcard shell/*.js shell/*.html shell/*.css) shell/_headers

all: $(DIST)/pob.mjs $(DIST)/codec.mjs $(DIST)/.shell $(DIST)/.pack

POB_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(VM_SRCS) $(HOST_SRCS) $(ZLIB_SRCS) $(ZSTD_SRCS) $(WEBP_SRCS))
CODEC_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(CODEC_SRCS))

$(BUILD)/%.o: %.c $(HDRS)
	@mkdir -p $(dir $@)
	$(EMCC) $(CFLAGS) -c -o $@ $<

$(DIST)/pob.mjs: $(POB_OBJS) shell/lib.js
	@mkdir -p $(DIST)
	$(EMCC) $(LDFLAGS) -o $@ $(POB_OBJS)

$(DIST)/codec.mjs: $(CODEC_OBJS)
	@mkdir -p $(DIST)
	$(EMCC) $(CODEC_LDFLAGS) -o $@ $(CODEC_OBJS)

$(DIST)/.shell: $(SHELL_FILES)
	@mkdir -p $(DIST)
	cp $(filter-out shell/lib.js,$(SHELL_FILES)) $(DIST)/
	@touch $@

# Image extents for the asset index, from the same decoder (built natively)
HOSTCC ?= cc
$(BUILD)/imginfo: tools/imginfo.c host/codec.c host/codec.h $(ZSTD_SRCS) $(WEBP_SRCS)
	@mkdir -p $(BUILD)
	$(HOSTCC) -O2 -DZSTD_DISABLE_ASM -DZSTD_MULTITHREAD=0 -Ihost -Ithird_party/zstd -Ithird_party/stb -Ithird_party/bcdec \
		-Ithird_party/libwebp -o $@ tools/imginfo.c host/codec.c $(ZSTD_SRCS) $(WEBP_SRCS) -lm

# The program files: always repacked, the packer skips unchanged output
$(DIST)/.pack: $(BUILD)/imginfo FORCE
	$(PYTHON) tools/pack.py --repo .. --out $(DIST) --imginfo $(BUILD)/imginfo

serve:
	$(PYTHON) tools/serve.py $(DIST)

clean:
	rm -rf $(DIST) $(BUILD)

FORCE:
.PHONY: all serve clean FORCE
