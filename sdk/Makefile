# SPDX-License-Identifier: GPL-3.0-or-later
# nnnix SDK: build loadable programs (NXE files) with clang and ld.lld.
#   make                  every examples/*.c, into build/NAME.nxe
#   make build/foo.nxe    from foo.c here or in examples/
#   make STACK=2048 ...   task stack for the programs (default: the loader's 1024)
# Install a program with tools/nncp.py put build/foo.nxe /bin/foo, then run `foo`.

SDK     := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
include $(SDK)/../tools/toolchain.mk
SDK_RULES := $(SDK)/Makefile $(SDK)/../tools/toolchain.mk
CLANG   ?= clang
# llvm-ar unless AR is given (make's built-in default `ar` does not count).
ifeq ($(origin AR),default)
AR      := $(LLVM_BIN)llvm-ar
endif
PYTHON  ?= python3
STACK   ?= 0
CFLAGS  = --target=arm-none-eabi -mcpu=cortex-m0 -mthumb -Os -ffreestanding -fno-builtin \
          -ffunction-sections -fdata-sections -fno-exceptions -fropi -frwpi -Wall -Wextra -std=c11 \
          -I$(SDK)/include -I$(SDK)/../lib
LDFLAGS = -nostdlib -fuse-ld=lld -Wl,-T,$(SDK)/nxe.ld,--emit-relocs,--gc-sections
SDK_CONFIG := $(call nnnix_quote,$(CLANG)) $(call nnnix_quote,$(AR)) \
              $(call nnnix_quote,$(CFLAGS)) $(call nnnix_quote,$(LDFLAGS))

vpath %.c . $(SDK)/examples
PROGRAMS = $(patsubst $(SDK)/examples/%.c,build/%.nxe,$(wildcard $(SDK)/examples/*.c))

.PHONY: all clean
.SECONDARY:
all: $(PROGRAMS) build/libnnfont.a

build/lib/nnfont.o: $(SDK)/lib/nnfont.c $(SDK)/include/nnfont.h $(SDK_RULES) build/.sdk-config
	@mkdir -p $(dir $@)
	$(CLANG) $(CFLAGS) -MMD -MP -c $< -o $@

build/libnnfont.a: build/lib/nnfont.o
	$(AR) rcs $@ $^

build/crt0.o: $(SDK)/crt0.c $(SDK)/include/nnnix.h $(SDK_RULES) build/.sdk-config
	@mkdir -p build
	$(CLANG) $(CFLAGS) -MMD -MP -c $< -o $@

build/%.o: %.c $(SDK)/include/nnnix.h $(SDK)/../lib/nnv.h $(SDK_RULES) build/.sdk-config
	@mkdir -p build
	$(CLANG) $(CFLAGS) -MMD -MP -c $< -o $@

build/%.elf: build/%.o build/crt0.o build/libnnfont.a $(SDK)/nxe.ld $(SDK_RULES)
	$(CLANG) $(CFLAGS) $(LDFLAGS) build/crt0.o $< build/libnnfont.a -o $@

# The demo renders UTF-8 while making filesystem/device calls on its stack.
build/fontdemo.nxe: build/fontdemo.elf $(SDK)/../tools/mknxe.py $(SDK_RULES)
	$(PYTHON) $(SDK)/../tools/mknxe.py --stack 2048 $< $@

# Device syscalls and diagnostic formatting run on the application's stack.
build/grayfreq.nxe: build/grayfreq.elf $(SDK)/../tools/mknxe.py $(SDK_RULES)
	$(PYTHON) $(SDK)/../tools/mknxe.py --stack 1536 $< $@

build/lcdpwm.nxe: build/lcdpwm.elf $(SDK)/../tools/mknxe.py $(SDK_RULES)
	$(PYTHON) $(SDK)/../tools/mknxe.py --stack 2048 $< $@

build/lcdphase.nxe: build/lcdphase.elf $(SDK)/../tools/mknxe.py $(SDK_RULES)
	$(PYTHON) $(SDK)/../tools/mknxe.py --stack 2048 $< $@

build/graysync.nxe: build/graysync.elf $(SDK)/../tools/mknxe.py $(SDK_RULES)
	$(PYTHON) $(SDK)/../tools/mknxe.py --stack 2048 $< $@

build/grayshow.nxe: build/grayshow.elf $(SDK)/../tools/mknxe.py $(SDK_RULES)
	$(PYTHON) $(SDK)/../tools/mknxe.py --stack 2048 $< $@

# Changing STACK only repackages programs using the configurable default.
.PHONY: FORCE
build/.sdk-config: FORCE
	$(call nnnix_stamp,$(SDK_CONFIG),$(call nnnix_tool,$(CLANG)); $(call nnnix_tool,ld.lld); $(call nnnix_tool,$(AR)))
build/.stack: FORCE
	@mkdir -p build
	@echo '$(STACK)' | cmp -s - $@ || echo '$(STACK)' > $@

build/%.nxe: build/%.elf $(SDK)/../tools/mknxe.py build/.stack $(SDK_RULES)
	$(PYTHON) $(SDK)/../tools/mknxe.py --stack $(STACK) $< $@

clean:
	rm -rf build

-include $(wildcard build/*.d build/lib/*.d)
