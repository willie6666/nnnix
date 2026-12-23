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
# Recent SDKs define memcpy and friends as fortify macros, which the host tests
# that include lib/string.h cannot parse.
HOSTCC ?= /usr/bin/cc -D_FORTIFY_SOURCE=0
HOST_GC := -Wl,-dead_strip
else
HOST_GC := -Wl,--gc-sections
endif

# Preserve the timestamp when tools and flags are unchanged. Capture flags at
# top level: target-specific flags can otherwise leak into a shared prerequisite.
nnnix_quote = '$(subst ','"'"',$(1))'
nnnix_tool = command -v $(call nnnix_quote,$(firstword $(1))) || :; $(1) --version 2>/dev/null || :
define nnnix_stamp
	@mkdir -p $(@D)
	@{ printf '%s\n' $(1); $(2); } > "$@.tmp"
	@if cmp -s "$@.tmp" "$@"; then rm -f "$@.tmp"; else mv -f "$@.tmp" "$@"; fi
endef
