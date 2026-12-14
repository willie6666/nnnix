# SPDX-License-Identifier: GPL-3.0-or-later
# Keep Homebrew's cross tools local to make. Apple clang is still used for host tests.
ifeq ($(shell uname -s),Darwin)
BREW_PREFIX := $(shell brew --prefix 2>/dev/null)
ifneq ($(BREW_PREFIX),)
LLVM_BIN := $(BREW_PREFIX)/opt/llvm/bin/
CLANG   ?= $(LLVM_BIN)clang
OBJCOPY ?= $(LLVM_BIN)llvm-objcopy
SIZE    ?= $(LLVM_BIN)llvm-size
export PATH := $(LLVM_BIN):$(BREW_PREFIX)/opt/lld/bin:$(PATH)
endif
HOSTCC ?= /usr/bin/cc
HOST_GC := -Wl,-dead_strip
else
HOST_GC := -Wl,--gc-sections
endif
