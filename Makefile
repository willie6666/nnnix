# SPDX-License-Identifier: GPL-3.0-or-later
# nnnix build. Targets:
#   make standard   Standard firmware (more XIP for apps) and /bin programs
#   make diagnostic Diagnostic firmware (full on-target diagnostics) and /bin programs
#   make flash-standard / flash-diagnostic    program APROM through Nu-Link
#   make status-standard / status-diagnostic  reset and read boot/network status
#   make size-standard / size-diagnostic      section sizes and firmware/NXE XIP capacity
#   make test       flash Diagnostic firmware + on-target tests (needs sudo for the test netns)
#   make host-test  unit tests that run on the build machine
#   make test-voxdetail-stack  check a deep ARM render path (LLVM readelf)
# Legacy: bare make and all still build Diagnostic. compact still builds
# Standard; flash/status/size and their existing compact variants still work.

include tools/toolchain.mk

CLANG   ?= clang
HOSTCC  ?= cc
OBJCOPY ?= llvm-objcopy
SIZE    ?= llvm-size
READELF ?= llvm-readelf
PYTHON  ?= $(or $(wildcard .venv/bin/python3),python3)
# Kernel size; use OPT=-Os for comparison. NXE programs set their own flags. LDROM keeps -Os.
OPT     ?= -Oz

VERSION := $(shell git describe --always --dirty --tags 2>/dev/null || echo unknown)

CFLAGS  = --target=arm-none-eabi -mcpu=cortex-m0 -mthumb $(OPT) -g \
          -ffreestanding -fno-builtin -ffunction-sections -fdata-sections \
          -Wall -Wextra -Werror -std=c11 -DNNNIX_VERSION='"$(VERSION)"' \
          -DLFS_CONFIG=lfs_port.h -DLFS_NAME_MAX=31 -Ifs -Ithird_party/littlefs
LDFLAGS = -nostdlib -fuse-ld=lld -Wl,-T,arch/nuc140/link.ld,--gc-sections,-Map,$(@:.elf=.map)

SRCS = $(wildcard arch/nuc140/*.c kernel/*.c drivers/*.c lib/*.c net/*.c fs/*.c user/*.c) third_party/littlefs/lfs.c
OBJS = $(SRCS:%.c=build/%.o)

.PHONY: all flash status test host-test size clean sdk boot programs fonts
all: build/nnnix.bin programs
BUILD_RULES = Makefile tools/toolchain.mk

build/%.o: %.c $(BUILD_RULES) build/.arm-config
	@mkdir -p $(dir $@)
	$(CLANG) $(CFLAGS) -MMD -MP -c $< -o $@

# Upstream code is kept unmodified, so its warnings are not errors here.
build/third_party/littlefs/lfs.o: third_party/littlefs/lfs.c $(BUILD_RULES) build/.arm-config
	@mkdir -p $(dir $@)
	$(CLANG) $(CFLAGS) -Wno-error -w -MMD -MP -c $< -o $@

# Both profiles use LTO where possible, while entry/flash/runtime
# objects remain native. Diagnostics are still enabled only in Diagnostic.
COMPACT_ARCH_LTO = $(addprefix build/arch/nuc140/,board.o wdt.o)
COMPACT_NATIVE = $(filter-out $(COMPACT_ARCH_LTO),$(filter build/arch/%,$(OBJS))) \
                 build/lib/aeabi.o build/lib/string.o
COMPACT_LTO = $(patsubst build/%,build/compact/%,$(filter-out $(COMPACT_NATIVE),$(OBJS)))
COMPACT_OBJS = $(COMPACT_NATIVE) $(COMPACT_LTO)
$(filter-out $(COMPACT_NATIVE),$(OBJS)): CFLAGS += -flto
COMPACT_DIAG ?= 0
ifneq ($(COMPACT_DIAG),0)
ifneq ($(COMPACT_DIAG),1)
$(error COMPACT_DIAG must be 0 or 1)
endif
endif
COMPACT_DEFS = -DNNNIX_COMPACT $(if $(filter 1,$(COMPACT_DIAG)),-DNNNIX_COMPACT_DIAG)
build/compact/.diag: FORCE
	@mkdir -p $(@D)
	@echo '$(COMPACT_DIAG)' | cmp -s - $@ || echo '$(COMPACT_DIAG)' > $@
build/compact/kernel/main.o: build/.version
# Compare chains instead of jump tables where that is smaller with clang
# (menu keys and pages, device switches, shell built-ins); not on hot paths.
NO_JUMP_TABLES = kernel/menu.o fs/devfs.o user/shtest.o user/shprintf.o user/shflow.o
$(NO_JUMP_TABLES:%=build/%) $(NO_JUMP_TABLES:%=build/compact/%): CFLAGS += -fno-jump-tables
# Keep both profiles within the tested NXE layout without dropping features.
$(addprefix build/,kernel/tty.o kernel/ledit.o lib/fmt.o): CFLAGS += -fno-jump-tables
$(addprefix build/,fs/usbfs.o lib/fmt.o): CFLAGS += -fno-inline-functions
$(addprefix build/compact/,kernel/tty.o kernel/ledit.o lib/fmt.o): CFLAGS += -fno-jump-tables
$(addprefix build/compact/,fs/usbfs.o lib/fmt.o): CFLAGS += -fno-inline-functions
build/compact/third_party/littlefs/lfs.o: CFLAGS += -w
$(COMPACT_LTO): build/compact/%.o: %.c build/.arm-config build/compact/.diag $(BUILD_RULES)
	@mkdir -p $(@D)
	$(CLANG) $(CFLAGS) $(COMPACT_DEFS) -flto -MMD -MP -c $< -o $@

build/compact/nnnix.elf build/nnnix.elf: LDFLAGS += -Wl,--icf=safe
# Standard keeps larger applications in APROM XIP. Promote suitable
# constants into Thumb literal pools to free pages without removing services.
ifeq ($(COMPACT_DIAG),0)
build/compact/nnnix.elf: LDFLAGS += -Wl,-mllvm,-arm-promote-constant,-mllvm,-arm-promote-constant-max-size=128
endif
build/compact/nnnix.elf: $(COMPACT_OBJS)
build/nnnix.elf: $(OBJS)
build/nnnix.elf build/compact/nnnix.elf: arch/nuc140/link.ld $(BUILD_RULES)
	$(CLANG) $(CFLAGS) $(LDFLAGS) $(filter %.o,$^) -o $@
	@$(SIZE) $@

build/nnnix.bin build/compact/nnnix.bin: %.bin: %.elf
	$(OBJCOPY) -O binary $< $@

# Public profile names. Keep the legacy goals and artifact paths stable.
.PHONY: standard diagnostic flash-standard flash-diagnostic status-standard status-diagnostic size-standard size-diagnostic
standard: compact
diagnostic: all
	$(PYTHON) tools/nnsize.py --require picker --require edit --require play build/nnnix.bin
flash-standard: flash-compact
flash-diagnostic: flash
status-standard: status-compact
status-diagnostic: status
size-standard: build/compact/nnnix.bin programs
	$(SIZE) -A build/compact/nnnix.elf
	$(PYTHON) tools/nnsize.py --group remote,wget --group play,wget --group slide,picker --group play,picker --group picker,textinput --group picker,edit,textinput --group slide,textinput --group remote,textinput --group nsh,textinput --group vox,textinput $<
size-diagnostic: size

.PHONY: compact flash-compact status-compact
compact: build/compact/nnnix.bin programs
	$(PYTHON) tools/nnsize.py --require vox --require textinput --require-group slide,picker --require-group play,picker --require-group picker,textinput --require-group picker,edit,textinput --require-group slide,textinput --require-group remote,textinput --require-group nsh,textinput --require-group vox,textinput --require-group telnetio,nsh,httpd2 --require-group menuui,nsh,telnetio,httpd2 --require-edge telnetio,1024 --require-edge httpd2,4096 --require-edge nsh,shell $<
flash-compact: build/compact/nnnix.bin compact
	$(PYTHON) tools/flash.py $<
status-compact: build/compact/nnnix.bin
	$(PYTHON) tools/board_status.py --compact
-include $(COMPACT_LTO:.o=.d)

# Rebuild main.o when the git version changes.
build/kernel/main.o: build/.version
build/.version: FORCE
	@mkdir -p build
	@echo '$(VERSION)' | cmp -s - $@ || echo '$(VERSION)' > $@
FORCE:

# VERSION has its own stamp for the objects that embed it. With the compiler,
# assembler/linker tools or flags changed, rebuild the corresponding images.
ARM_CONFIG := $(call nnnix_quote,$(CLANG)) $(call nnnix_quote,$(OBJCOPY)) \
              $(call nnnix_quote,$(filter-out -DNNNIX_VERSION=%,$(CFLAGS))) $(call nnnix_quote,$(LDFLAGS))
build/.arm-config: FORCE
	$(call nnnix_stamp,$(ARM_CONFIG) $(BOOT_CONFIG),$(call nnnix_tool,$(CLANG)); $(call nnnix_tool,ld.lld); $(call nnnix_tool,$(OBJCOPY)))

HOST_CONFIG := $(call nnnix_quote,$(HOSTCC)) $(call nnnix_quote,$(HOST_GC))
build/.host-config: FORCE
	$(call nnnix_stamp,$(HOST_CONFIG) $(call nnnix_quote,$(LFS_HOST)),$(call nnnix_tool,$(HOSTCC)))

flash: build/nnnix.bin
	$(PYTHON) tools/flash.py build/nnnix.bin

status: build/nnnix.bin
	$(PYTHON) tools/board_status.py

# Programs for /bin, built like the SDK's (sdk/Makefile: -fropi -frwpi, run
# from APROM by kernel/xip.c) from the commands in bin/: bin/main.c calls
# cmd_NAME. tools/nnupdate.py --bin build/bin installs them.
# Both firmware profiles keep these tools out of nsh to free APROM.
# Install the NXE files into /bin on littlefs before scripts need them.
MOVED = mkfile sum sysctl netstat nc ntpdate date
# /bin/head serves both head and tail; nsh preserves the invocation name.
PROGRAMS = nsh play ed edit wc head grep hexdump wget host snake tetris flappy slide picker textinput remote ping vox voxsetup $(MOVED)
PROG_SRCS_nsh = user/nsh.c user/shparse.c user/shflow.c user/shtest.c user/shprintf.c
PROG_SRCS_play = bin/play.c bin/video_browser.c
PROG_SRCS_remote = bin/remote.c
PROG_SRCS_ed = bin/ed.c bin/edcore.c
PROG_SRCS_edit = bin/edit.c bin/usbedit.c
PROG_SRCS_wc = bin/textutil.c
PROG_SRCS_head = bin/textutil.c
PROG_SRCS_grep = bin/textutil.c
PROG_SRCS_hexdump = bin/textutil.c
PROG_SRCS_wget = bin/wget.c bin/url.c
PROG_SRCS_host = bin/host.c lib/dns.c
PROG_SRCS_ping = bin/ping.c
PROG_SRCS_mkfile = user/fileutil.c
PROG_SRCS_sum = user/fileutil.c
PROG_SRCS_sysctl = user/sysctl.c
PROG_SRCS_netstat = user/netutil.c lib/dns.c
PROG_SRCS_nc = user/netutil.c lib/dns.c
PROG_SRCS_ntpdate = user/netutil.c lib/dns.c
PROG_SRCS_date = lib/time.c
PROG_SRCS_snake = bin/snake.c bin/game.c
PROG_SRCS_tetris = bin/tetris.c bin/game.c
PROG_SRCS_flappy = bin/flappy.c bin/game.c
PROG_SRCS_slide = bin/slide.c
PROG_SRCS_picker = bin/picker.c
PROG_SRCS_textinput = bin/textinput.c bin/textedit.c
PROG_SRCS_voxsetup = bin/voxsetup.c
PROG_SRCS_vox = bin/vox.c bin/vox_proto.c bin/vox_world.c bin/vox_store.c bin/vox_render.c
PROG_CFLAGS = --target=arm-none-eabi -mcpu=cortex-m0 -mthumb -Os -ffreestanding -fno-builtin \
              -ffunction-sections -fdata-sections -fropi -frwpi -Wall -Wextra -Werror -std=c11 -Isdk/include -Ilib
PROG_LDFLAGS = -nostdlib -fuse-ld=lld -Wl,-T,sdk/nxe.ld,--emit-relocs,--gc-sections
PROG_CONFIG := $(call nnnix_quote,$(CLANG)) $(call nnnix_quote,$(PROG_CFLAGS)) $(call nnnix_quote,$(PROG_LDFLAGS))
build/.prog-config: FORCE
	$(call nnnix_stamp,$(PROG_CONFIG),$(call nnnix_tool,$(CLANG)); $(call nnnix_tool,ld.lld))

programs: $(PROGRAMS:%=build/bin/%.nxe) build/bin/telnetio.nxe build/bin/httpd2.nxe build/bin/menuui.nxe
	@rm -f build/bin/tail.nxe build/bin/httpio.nxe build/bin/httpd.nxe  # retired generated artifact; never touch the board
# Private, stateless Telnet transport. Callback code is called from native
# TTYs without an r9 switch, so this image must have no writable globals.
build/bin/telnetio.nxe: build/bin/telnetio.elf tools/mknxe.py $(BUILD_RULES)
	$(PYTHON) tools/mknxe.py --native telnetio $< $@
build/bin/telnetio.elf: build/prog/telnet_io.o build/prog/telnet_wire.o sdk/nxe.ld $(BUILD_RULES)
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) $(PROG_LDFLAGS) $(filter %.o,$^) -o $@
build/prog/telnet_io.o: net/telnet_io.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -fno-ropi -DNNNIX_TELNET_NXE -MMD -MP -c $< -o $@
build/prog/telnet_wire.o: net/telnet.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -fno-ropi -MMD -MP -c $< -o $@
# The HTTP module shares the native request code with Diagnostic.
HTTP_NXE_OBJ = $(addprefix build/prog/httpd/,net/http.o net/http_transfer.o lib/string.o lib/aeabi.o)
build/bin/httpd2.nxe: build/bin/httpd2.elf tools/mknxe.py $(BUILD_RULES)
	$(PYTHON) tools/mknxe.py --native httpd2 $< $@
build/bin/httpd2.elf: PROG_LDFLAGS += -Wl,-e,http_daemon_run
build/bin/httpd2.elf: $(HTTP_NXE_OBJ) sdk/nxe.ld $(BUILD_RULES)
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) $(PROG_LDFLAGS) $(filter %.o,$^) -o $@
$(HTTP_NXE_OBJ): build/prog/httpd/%.o: %.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -fno-ropi -DNNNIX_HTTP_NXE -MMD -MP -c $< -o $@
# Private, stateless launcher renderer. Standard unpins it before a game.
build/bin/menuui.nxe: build/bin/menuui.elf tools/mknxe.py $(BUILD_RULES)
	$(PYTHON) tools/mknxe.py --native menuui $< $@
MENU_NXE_OBJ = $(addprefix build/prog/menuui/,kernel/menu.o lib/string.o lib/aeabi.o)
build/bin/menuui.elf: PROG_LDFLAGS += -Wl,-e,menu_render_overlay
build/bin/menuui.elf: $(MENU_NXE_OBJ) sdk/nxe.ld $(BUILD_RULES)
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) $(PROG_LDFLAGS) $(filter %.o,$^) -o $@
$(MENU_NXE_OBJ): build/prog/menuui/%.o: %.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -fno-ropi -DNNNIX_MENU_NXE -MMD -MP -c $< -o $@
# Link the same UI helpers with an on-demand framebuffer. Concurrent
# caller/child programs only need a framebuffer while they own the LCD.
build/bin/play.elf build/bin/slide.elf build/bin/picker.elf build/bin/edit.elf build/bin/voxsetup.elf: build/prog/slide_game.o
build/prog/slide_game.o: bin/game.c Makefile build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -fno-jump-tables -DSLIDE_FRAME_HEAP -MMD -MP -c $< -o $@
# Textinput consumes raw events; leave gameplay key mapping out of its slot.
build/bin/textinput.elf: build/prog/textinput_game.o
build/prog/textinput_game.o: bin/game.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -DSLIDE_FRAME_HEAP -DTEXTINPUT_EVENTS_ONLY -MMD -MP -c $< -o $@
# With LLVM 21 these commands each release a 512-byte XIP page. Limit -Oz to
# their objects: e.g. sum is smaller with the normal -Os. game.o is shared
# by Flappy, Snake and Tetris; Tetris also shrinks, but stays in the same slot.
SMALL_PROG_OBJS = ed edcore flappy snake game wget url ping lib/time
$(addsuffix .o,$(addprefix build/prog/,$(SMALL_PROG_OBJS))): PROG_CFLAGS += -Oz
# Keep LCD apps within the XIP budgets. In particular, Diagnostic still has
# to fit each standalone file app after growing the resident firmware.
LCD_SMALL = build/prog/edit.o build/prog/usbedit.o build/prog/play.o build/prog/video_browser.o build/prog/picker.o
$(LCD_SMALL): PROG_CFLAGS += -Oz -fno-jump-tables
build/bin/edit.elf build/bin/play.elf build/bin/picker.elf: PROG_LDFLAGS += -Wl,--icf=safe
build/prog/slide.o build/prog/textinput.o build/prog/textedit.o: PROG_CFLAGS += -Oz
# Fit the standalone editor in six KiB including the XIP header.
build/bin/textinput.elf: PROG_LDFLAGS += -Wl,--icf=safe
build/prog/textedit.o build/prog/textinput.o: PROG_CFLAGS += -fno-jump-tables
build/prog/slide.o build/prog/picker.o build/prog/textinput.o build/prog/textedit.o: Makefile
# Keep Vox alongside textinput in Standard XIP. Leave RAM accesses RWPI,
# but let mknxe encode absolute read-only references as text relocations:
# fewer instructions at use sites, paid for in the NXE's relocation table.
VOX_SMALL = build/prog/vox.o build/prog/vox_proto.o build/prog/vox_store.o build/prog/vox_world.o build/prog/vox_render.o
$(VOX_SMALL): PROG_CFLAGS += -Oz -fno-ropi
$(VOX_SMALL): Makefile
build/bin/vox.elf: PROG_LDFLAGS += -Wl,--icf=safe
build/bin/vox.elf: build/prog/vox_game.o Makefile
# The optional experiment shares gameplay code but uses /etc/vox or explicit
# CLI arguments instead of pinning the full game alongside the text editor.
VOX_DETAIL_OBJS = $(VOX_SMALL:build/prog/%.o=build/prog/detail_%.o)
# Near stair/fence rays retain the DDA and model frames at the same time.
# Allow for the Cortex-M0 task switch and its 128-byte red zone as well.
VOX_DETAIL_STACK = 1280
# voxmob is a separate opt-in image of the complete detailed client.
VOX_MOB_OBJS = $(VOX_SMALL:build/prog/%.o=build/prog/mob_%.o)
VOX_EXPERIMENTS := voxdetail voxmob
.PHONY: $(VOX_EXPERIMENTS) $(VOX_EXPERIMENTS:%=test-%-stack)
$(VOX_EXPERIMENTS): %: build/experimental/%.nxe
voxmob: build/experimental/mobs.vmb
build/experimental/mobs.vmb: tools/mkvoxmob.py
	@mkdir -p $(@D)
	$(PYTHON) $< $@
$(VOX_EXPERIMENTS:%=test-%-stack): test-%-stack: build/experimental/%.nxe build/experimental/%.elf
	$(PYTHON) tests/host/test_voxdetail_stack.py "$(READELF)" $(word 2,$^) $<
build/experimental/voxdetail.elf: $(VOX_DETAIL_OBJS)
build/experimental/voxmob.elf: $(VOX_MOB_OBJS)
# Only the ordinary legacy Vox image edits its endpoint inside the game.
# Detailed images use the shared external setup program.
build/prog/vox_detail_game.o: bin/game.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -DVOX_INPUT -DVOX_DETAIL_INPUT -Oz -MMD -MP -c $< -o $@
VOX_RUNTIME_OBJS := build/prog/vox_detail_game.o build/prog/main_voxdetail.o build/prog/detail_crt0.o
$(VOX_EXPERIMENTS:%=build/experimental/%.elf): $(VOX_RUNTIME_OBJS) sdk/nxe.ld $(BUILD_RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) $(PROG_LDFLAGS) -Wl,--icf=safe $(filter $(VOX_DETAIL_OBJS) $(VOX_MOB_OBJS),$^) $(VOX_RUNTIME_OBJS) -o $@
$(VOX_EXPERIMENTS:%=build/experimental/%.nxe): build/experimental/%.nxe: build/experimental/%.elf tools/mknxe.py $(BUILD_RULES)
	$(PYTHON) tools/mknxe.py --stack $(VOX_DETAIL_STACK) $< $@
.SECONDARY: $(VOX_EXPERIMENTS:%=build/experimental/%.elf)
$(VOX_DETAIL_OBJS): build/prog/detail_%.o: bin/%.c
$(VOX_MOB_OBJS): build/prog/mob_%.o: bin/%.c
# Thumb literal pools keep the faster renderer in the original XIP span.
$(VOX_MOB_OBJS): PROG_CFLAGS += -DVOX_MOB -mllvm -arm-promote-constant -mllvm -arm-promote-constant-max-size=128
build/prog/mob_vox_proto.o: PROG_CFLAGS += -fno-jump-tables
$(VOX_DETAIL_OBJS) $(VOX_MOB_OBJS): Makefile build/.prog-config
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) -Oz -fno-ropi -fstack-size-section -DVOX_DETAIL -Dcmd_vox=cmd_voxdetail -MMD -MP -c $(filter %.c,$^) -o $@
build/prog/main_voxdetail.o: PROG_CFLAGS += -fstack-size-section
build/prog/detail_crt0.o: sdk/crt0.c sdk/include/nnnix.h $(BUILD_RULES) build/.prog-config
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) -fstack-size-section -MMD -MP -c $< -o $@
build/prog/vox_game.o: bin/game.c Makefile build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -DVOX_INPUT -Oz -MMD -MP -c $< -o $@
build/prog/%.o: bin/%.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) -MMD -MP -c $< -o $@
build/prog/crt0.o: sdk/crt0.c sdk/include/nnnix.h $(BUILD_RULES) build/.prog-config
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) -MMD -MP -c $< -o $@
build/prog/main_%.o: bin/main.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) -DMAIN=cmd_$* -MMD -MP -c $< -o $@
build/prog/user/%.o: user/%.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -DNNNIX_PROGRAM -MMD -MP -c $< -o $@
# The date command still needs text parsing. Calendar conversion and formatting
# are already in the firmware's nn_lib table, reached through crt0.
build/prog/lib/time.o: PROG_CFLAGS += -DNNNIX_TIME_PARSE_ONLY
build/prog/lib/time.o: Makefile
build/prog/lib/%.o: lib/%.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) -MMD -MP -c $< -o $@
prog_objs = $(patsubst %.c,build/prog/%.o,$(patsubst bin/%,%,$(PROG_SRCS_$1)))
.SECONDEXPANSION:
build/bin/%.elf: build/prog/crt0.o build/prog/main_%.o $$(call prog_objs,$$*) sdk/nxe.ld $(BUILD_RULES)
	@mkdir -p $(dir $@)
	$(CLANG) $(PROG_CFLAGS) $(PROG_LDFLAGS) $(filter %.o,$^) -o $@
# Link targets to explicit size-optimized objects, not inherited target flags:
# shared prerequisites must build identically regardless of make goal order.
build/bin/nsh.elf: build/prog/user/small_fileutil.o build/prog/user/small_netutil.o build/prog/lib/small_dns.o
build/bin/date.elf: build/prog/user/small_netutil.o
build/bin/ping.elf build/bin/wget.elf: build/prog/lib/small_dns.o
build/prog/user/small_%.o: user/%.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -DNNNIX_PROGRAM -MMD -MP -c $< -o $@
build/prog/lib/small_dns.o: lib/dns.c $(BUILD_RULES) build/.prog-config
	@mkdir -p $(@D)
	$(CLANG) $(PROG_CFLAGS) -Oz -MMD -MP -c $< -o $@
# Use the same stack budget as the firmware task that hosts the external shell.
NSH_NXE_STACK = $(shell awk '$$1 == "#define" && $$2 == "NSH_NXE_STACK" {sub(/u$$/, "", $$3); print $$3}' user/rescue.h)
build/bin/nsh.nxe: build/bin/nsh.elf tools/mknxe.py user/rescue.h $(BUILD_RULES)
	$(PYTHON) tools/mknxe.py --stack $(NSH_NXE_STACK) $< $@
build/prog/user/nsh.o build/prog/user/shparse.o build/prog/user/shflow.o build/prog/user/shprintf.o build/prog/user/shtest.o: PROG_CFLAGS += -Oz
build/bin/%.nxe: build/bin/%.elf tools/mknxe.py $(BUILD_RULES)
	$(PYTHON) tools/mknxe.py $< $@
.SECONDARY: $(PROGRAMS:%=build/bin/%.elf) $(PROGRAMS:%=build/prog/main_%.o) $(patsubst bin/%.c,build/prog/%.o,$(wildcard bin/*.c)) $(foreach p,$(PROGRAMS),$(call prog_objs,$(p)))

# LDROM bootloader (boot/): at most 4 KiB.
BOOT_OBJS = build/boot/boot.o build/boot/update.o
BOOT_CFLAGS = $(filter-out $(OPT),$(CFLAGS)) -Os
BOOT_CONFIG := $(call nnnix_quote,$(filter-out -DNNNIX_VERSION=%,$(BOOT_CFLAGS)))
# A static pattern rule: Make 3.81 (macOS) takes the first matching pattern
# rule, which would be build/%.o above, with the kernel's flags.
$(BOOT_OBJS): build/boot/%.o: boot/%.c lib/fwupdate.h boot/update.h build/.version $(BUILD_RULES) build/.arm-config
	@mkdir -p $(dir $@)
	$(CLANG) $(BOOT_CFLAGS) -DBOOT_VERSION='"$(VERSION)"' -MMD -MP -c $< -o $@
build/boot.elf: $(BOOT_OBJS) boot/link.ld $(BUILD_RULES) build/.arm-config
	$(CLANG) $(BOOT_CFLAGS) -nostdlib -fuse-ld=lld -Wl,-T,boot/link.ld,--gc-sections $(BOOT_OBJS) -o $@
build/boot.bin: build/boot.elf
	$(OBJCOPY) -O binary $< $@
	@test $$(wc -c < $@) -le 4096 || { echo "boot.bin is larger than LDROM (4 KiB)"; exit 1; }
	@echo "boot.bin: $$(wc -c < $@) bytes of 4096"
boot: build/boot.bin

# Loadable example programs (sdk/), built before the tests upload them.
sdk:
	$(MAKE) -C sdk

# Explicit network download; ordinary builds and host tests remain offline.
fonts:
	$(PYTHON) tools/prepare_wqy.py

test: build/nnnix.bin programs sdk
	sudo $(PYTHON) tools/nntest.py --flash build/nnnix.bin

HOST_TESTS = build/host/test_lib build/host/test_aeabi build/host/test_input build/host/test_kmem build/host/test_task build/host/test_launch build/host/test_tty build/host/test_telnetd build/host/test_telnet_lifecycle build/host/test_pipe build/host/test_tty_io build/host/test_console build/host/test_shparse build/host/test_http \
             build/host/test_time build/host/test_ed build/host/test_rootfs build/host/test_usbfs build/host/test_boot build/host/test_nnv build/host/test_xip build/host/test_scrollback \
             build/host/test_url build/host/test_spi build/host/test_ch376 build/host/test_w5500 build/host/test_inputev build/host/test_audio build/host/test_socket build/host/test_dns build/host/test_dhcp build/host/test_dhcp_standard build/host/test_wget build/host/test_remote build/host/test_netcmd build/host/test_shprintf build/host/test_modules
HOST_TESTS += build/host/test_net build/host/test_vfs_path build/host/test_vfs_mutation build/host/test_stdio
HOST_TESTS += build/host/test_nnfont
HOST_TESTS += build/host/test_usbedit
HOST_TESTS += build/host/test_audio_driver
HOST_TESTS += build/host/test_nngray
HOST_TESTS += build/host/test_lcd build/host/test_lcdmode build/host/test_rtc
HOST_TESTS += build/host/test_lcdphase build/host/test_graysync build/host/test_grayshow
HOST_TESTS += build/host/test_grayfreq build/host/test_menu build/host/test_menu_lifecycle build/host/test_play
HOST_TESTS += build/host/test_textinput build/host/test_rescue
HOST_TESTS += build/host/test_vox_mob_bounds build/host/test_vox_mob_proto build/host/test_vox_proto build/host/test_vox_world build/host/test_vox_store build/host/test_vox_detail_store build/host/test_vox_detail
HOST_TESTS += build/host/test_sync build/host/test_fwupdate build/host/test_httpd build/host/test_httpd_overlay
HOST_TESTS += build/host/test_exec build/host/test_console_gray build/host/test_ed_save build/host/test_spiflash

# A real replay is opt-in: make host-test VOX_CAPTURE_DIR=build/mc.
# Verify all output siblings, including after restoring a partial build cache.
# Phony order-only prerequisites work with older GNU make on macOS, without
# relinking a host executable simply because its runtime fixture was checked.
VOX_CAPTURES = build/host/vox_synth.bin build/host/vox_synth.events
.PHONY: host-vox-fixtures
host-vox-fixtures:
	@mkdir -p build/host
	@set -e; bin=build/host/vox_synth.bin; events=build/host/vox_synth.events; \
	if test ! -s "$$bin" || test ! -s "$$events" || \
	   test tools/mcprobe.py -nt "$$bin" || test tools/mcprobe.py -nt "$$events"; then \
	    tmp=$$(mktemp -d build/host/.vox.XXXXXX); trap 'rm -rf "$$tmp"' EXIT; \
	    $(PYTHON) tools/mcprobe.py --synth "$$tmp/vox.bin" --events "$$tmp/vox.events"; \
	    test -s "$$tmp/vox.bin"; test -s "$$tmp/vox.events"; \
	    mv "$$tmp/vox.events" "$$events"; mv "$$tmp/vox.bin" "$$bin"; \
	fi

# The test includes the font sources itself.
build/host/test_textinput: tests/host/test_textinput.c bin/textinput.c bin/textedit.c drivers/font3x5.c drivers/font5x7.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -iquote sdk/include -iquote lib -fsanitize=undefined -fno-sanitize-recover=undefined $(filter-out drivers/%,$(filter %.c,$^)) -o $@

build/host/test_vox_world: tests/host/test_vox_world.c bin/vox_world.c bin/vox_render.c bin/vox_proto.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined,address -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_vox_detail build/host/test_vox_detail_store build/host/sim_voxdetail build/host/sim_voxmob: bin/vox_models.inc bin/vox_classify_table.inc bin/vox_extra_boxes.inc
build/host/test_vox_detail: tests/host/test_vox_detail.c bin/vox_world.c bin/vox_render.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DVOX_DETAIL -fsanitize=undefined,address -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_vox_store: tests/host/test_vox_store.c bin/vox_store.c bin/vox_world.c lib/fmt.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined,address -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_vox_detail_store: tests/host/test_vox_store.c bin/vox_store.c bin/vox_world.c bin/vox_render.c lib/fmt.c bin/vox_models.inc
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DVOX_DETAIL -fsanitize=undefined,address -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_vox_mob_bounds: tests/host/test_vox_mob_bounds.c bin/vox_world.c bin/vox_models.inc bin/vox_classify_table.inc bin/vox_extra_boxes.inc
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -DNNNIX_HOST -DVOX_MOB -DVOX_DETAIL -iquote sdk/include -iquote lib -ffunction-sections -fdata-sections -fsanitize=undefined -fno-sanitize-recover=undefined $(HOST_GC) $(filter %.c,$^) -o $@

build/host/test_vox_mob_proto: tests/host/test_vox_mob_proto.c bin/vox_proto.c bin/vox_proto.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DVOX_MOB -fsanitize=undefined,address -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_vox_proto: tests/host/test_vox_proto.c bin/vox_proto.c bin/vox_proto.h | host-vox-fixtures
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined,address -fno-sanitize-recover=undefined $< -o $@

build/host/test_play: tests/host/test_play.c bin/play.c lib/nnv.h sdk/include/nngray4.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -iquote sdk/include -iquote lib -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_menu_overlay.o: kernel/menu.c kernel/menu.h kernel/menu_api.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DNNNIX_MENU_NXE -Dmenu_cursor=menu_overlay_cursor -fsanitize=undefined -fno-sanitize-recover=undefined -c $< -o $@

build/host/test_menu: tests/host/test_menu.c kernel/menu.c kernel/menu.h kernel/menu_api.h net/netcfg.c lib/fmt.c drivers/font5x7.c drivers/font3x5.c build/host/test_menu_overlay.o
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< net/netcfg.c lib/fmt.c drivers/font5x7.c drivers/font3x5.c build/host/test_menu_overlay.o -o $@

build/host/test_menu_lifecycle: tests/host/test_menu_lifecycle.c kernel/menu.c kernel/menu.h kernel/menu_api.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@

build/host/test_grayfreq: tests/host/test_grayfreq.c sdk/examples/grayfreq.c sdk/include/nngray.h drivers/font3x5.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -iquote sdk/include -iquote lib -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< drivers/font3x5.c -o $@

build/host/test_lcdphase: tests/host/test_lcdphase.c sdk/examples/lcdphase.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -iquote sdk/include -iquote lib -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@

build/host/test_audio_driver: tests/host/test_audio_driver.c drivers/audio.c drivers/audio.h drivers/audioring.h
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@

build/host/test_graysync: tests/host/test_graysync.c sdk/examples/graysync.c drivers/font3x5.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -iquote sdk/include -iquote lib -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined,address -fno-sanitize-recover=undefined $< drivers/font3x5.c -o $@

build/host/test_grayshow: tests/host/test_grayshow.c sdk/examples/grayshow.c sdk/include/nngray4.h sdk/include/nngray.h drivers/font3x5.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -iquote sdk/include -iquote lib -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined,address -fno-sanitize-recover=undefined $< drivers/font3x5.c -o $@

build/host/test_lcd: tests/host/test_lcd.c drivers/lcd.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_rtc: tests/host/test_rtc.c drivers/rtc.c lib/time.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $< lib/time.c -o $@

build/host/test_lcdmode: tests/host/test_lcdmode.c kernel/console.c
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@

build/host/test_nngray: tests/host/test_nngray.c sdk/include/nngray.h
	@mkdir -p build/host
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@

build/host/test_nnfont: tests/host/test_nnfont.c sdk/lib/nnfont.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -iquote sdk/include -iquote lib -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_stdio: tests/host/test_stdio.c lib/stdio.c lib/fmt.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_net: tests/host/test_net.c net/net.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_vfs_path: tests/host/test_vfs_path.c fs/vfs.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_vfs_mutation: tests/host/test_vfs_mutation.c fs/vfs.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DNNNIX_VFS_SYNC_TEST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_lib: tests/host/test_lib.c lib/fmt.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_aeabi: tests/host/test_aeabi.c lib/aeabi.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_input: tests/host/test_input.c drivers/ch9350.c drivers/hidkey.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST $(filter %.c,$^) -o $@
build/host/test_kmem: tests/host/test_kmem.c kernel/kmem.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_task: tests/host/test_task.c kernel/task.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
build/host/test_launch: tests/host/test_launch.c kernel/launch.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_tty: tests/host/test_tty.c kernel/ledit.c net/telnet.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_telnetd: tests/host/test_telnetd.c net/telnet_io.c net/telnet.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< net/telnet.c -o $@
build/host/test_telnet_lifecycle: tests/host/test_telnet_lifecycle.c net/telnetd.c net/telnet_io.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DNNNIX_COMPACT -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
build/host/test_pipe: tests/host/test_pipe.c fs/pipe.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
build/host/test_rescue: tests/host/test_rescue.c user/rescue.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_tty_io: tests/host/test_tty_io.c kernel/tty.c kernel/ledit.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_console: tests/host/test_console.c kernel/vt.c drivers/kbd.c drivers/hidkey.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_shparse: tests/host/test_shparse.c user/shparse.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/sim_nsh: tests/host/nsh_sim.c user/nsh.c user/fileutil.c user/shparse.c user/shflow.c user/shtest.c user/shprintf.c lib/fmt.c lib/stdio.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/sim_textutil: tests/host/textutil_sim.c bin/textutil.c lib/fmt.c lib/stdio.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_http: tests/host/test_http.c net/http.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_httpd: tests/host/test_httpd.c net/http.c net/httpd.c net/http_transfer.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_httpd_overlay: tests/host/test_httpd.c net/http.c net/httpd.c net/http_transfer.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DNNNIX_COMPACT -DNNNIX_HTTP_NXE -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_time: tests/host/test_time.c lib/time.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_scrollback: tests/host/test_scrollback.c kernel/scrollback.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_url: tests/host/test_url.c bin/url.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
GAMES = snake tetris flappy slide picker play edit
build/host/sim_edit: bin/usbedit.c
build/host/sim_slide: bin/picker.c
build/host/sim_play: bin/picker.c bin/video_browser.c
build/host/sim_%: tests/host/game_sim.c bin/%.c bin/game.c lib/fmt.c drivers/font3x5.c drivers/font5x7.c sdk/include/nngray4.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -D_DEFAULT_SOURCE -DNNNIX_HOST -DGAME=cmd_$* $(if $(filter slide play,$*),-DSIM_SLIDE_PARENT) $(if $(filter play,$*),-DSIM_VIDEO_PARENT) $(if $(filter slide picker play edit,$*),-DSLIDE_FRAME_HEAP) -iquote sdk/include -iquote lib -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
# vox in the simulator, with a real connection: build/host/sim_vox -o DIR STEPS -- IP PORT NAME
VOX_SIM_SRCS := tests/host/game_sim.c bin/vox.c bin/vox_proto.c bin/vox_world.c bin/vox_store.c bin/vox_render.c bin/game.c lib/fmt.c drivers/font3x5.c drivers/font5x7.c sdk/include/nngray4.h
# Explicit test entry point for the argument-driven detailed Vox build.
build/host/sim_voxdetail build/host/sim_voxmob: $(VOX_SIM_SRCS) $(BUILD_RULES) build/.host-config
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -D_DEFAULT_SOURCE -DNNNIX_HOST -DVOX_INPUT -DVOX_DETAIL_INPUT -DVOX_DETAIL $(if $(filter %/sim_voxmob,$@),-DVOX_MOB) -DGAME=cmd_vox -iquote sdk/include -iquote lib -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/sim_voxsetup: tests/host/game_sim.c bin/game.c bin/voxsetup.c bin/textinput.c bin/textedit.c lib/fmt.c drivers/font3x5.c drivers/font5x7.c $(HOST_HEADERS) build/.host-config
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -D_DEFAULT_SOURCE -DNNNIX_HOST -DSIM_VOX_EXTERNAL -DSIM_VOX_SETUP -DSLIDE_FRAME_HEAP -DGAME=cmd_voxsetup -iquote sdk/include -iquote lib -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/sim_vox: $(VOX_SIM_SRCS) bin/textinput.c bin/textedit.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -D_DEFAULT_SOURCE -DNNNIX_HOST -DVOX_INPUT -DSIM_VOX_EXTERNAL -DGAME=cmd_vox -iquote sdk/include -iquote lib -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_inputev: tests/host/test_inputev.c kernel/inputev.c drivers/hidkey.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_socket: tests/host/test_socket.c net/socket.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_dhcp: tests/host/test_dhcp.c net/dhcp.c net/netcfg.c net/net.h drivers/w5500.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_dhcp_standard: tests/host/test_dhcp.c net/dhcp.c net/netcfg.c net/net.h drivers/w5500.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -DNNNIX_COMPACT -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_dns: tests/host/test_dns.c lib/dns.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_netcmd: tests/host/test_netcmd.c bin/ping.c user/netutil.c lib/dns.c lib/time.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_remote: tests/host/test_remote.c bin/remote.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_shprintf: tests/host/test_shprintf.c user/shprintf.c user/shtest.c lib/stdio.c lib/fmt.c lib/string.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_wget: tests/host/test_wget.c bin/wget.c bin/url.c lib/dns.c lib/string.c lib/savefile.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fno-builtin -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_spi: tests/host/test_spi.c drivers/spi.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_spiflash: tests/host/test_spiflash.c drivers/spiflash.c drivers/spiflash.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
build/host/test_usbedit: tests/host/test_usbedit.c bin/usbedit.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@

build/host/test_ch376: tests/host/test_ch376.c drivers/ch376.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_w5500: tests/host/test_w5500.c drivers/w5500.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
build/host/test_xip: tests/host/test_xip.c kernel/xip.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_ed: tests/host/test_ed.c bin/edcore.c lib/fmt.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_ed_save: tests/host/test_ed_save.c bin/ed.c bin/edcore.c lib/fmt.c lib/string.c lib/stdio.c fs/vfs.c fs/rootfs.c fs/lfs_port.c third_party/littlefs/lfs.c lib/savefile.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -Wno-unused-function -g -DNNNIX_HOST $(LFS_HOST) -fno-builtin -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_boot: tests/host/test_boot.c boot/update.c boot/wait.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
LFS_HOST = -DLFS_CONFIG=lfs_port.h -DLFS_NAME_MAX=31 -Ifs -Ithird_party/littlefs
build/host/test_rootfs: tests/host/test_rootfs.c fs/rootfs.c fs/lfs_port.c third_party/littlefs/lfs.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -g -DNNNIX_HOST $(LFS_HOST) -fsanitize=undefined -fno-sanitize-recover=undefined -c tests/host/test_rootfs.c -o $@.t.o
	$(HOSTCC) -std=c11 -w -g -DNNNIX_HOST $(LFS_HOST) -fsanitize=undefined -fno-sanitize-recover=undefined -Dlfs_fs_size=test_counted_fs_size -c fs/rootfs.c -o $@.r.o
	$(HOSTCC) -std=c11 -w -g -DNNNIX_HOST $(LFS_HOST) -fsanitize=undefined -fno-sanitize-recover=undefined -c fs/lfs_port.c -o $@.p.o
	$(HOSTCC) -std=c11 -w -g -DNNNIX_HOST $(LFS_HOST) -fsanitize=undefined -fno-sanitize-recover=undefined -c third_party/littlefs/lfs.c -o $@.l.o
	$(HOSTCC) -fsanitize=undefined $@.t.o $@.r.o $@.p.o $@.l.o -o $@
build/host/test_usbfs: tests/host/test_usbfs.c fs/usbfs.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_sync: tests/host/test_sync.c kernel/sync.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
build/host/test_fwupdate: tests/host/test_fwupdate.c kernel/fwupdate.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@

build/host/test_exec: tests/host/test_exec.c kernel/exec.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
build/host/test_console_gray: tests/host/test_console_gray.c kernel/console.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -ffunction-sections -fdata-sections $(HOST_GC) -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@

build/host/test_modules: tests/host/test_modules.c kernel/modules.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $(filter %.c,$^) -o $@
NNV_DEMOS = pattern bounce mixed tone
.PHONY: host-nnv-fixtures
host-nnv-fixtures:
	@mkdir -p build/host
	@set -e; for demo in $(NNV_DEMOS); do \
	    base=build/host/nnv_$$demo; files="nnv raw"; \
	    if test "$$demo" = tone; then files="$$files pcm"; fi; \
	    ready=1; for ext in $$files; do \
	        if test ! -s "$$base.$$ext" || test tools/mknnv.py -nt "$$base.$$ext"; then ready=0; fi; \
	    done; \
	    if test "$$ready" = 1; then continue; fi; \
	    tmp=$$(mktemp -d build/host/.nnv.XXXXXX); trap 'rm -rf "$$tmp"' EXIT; \
	    $(PYTHON) tools/mknnv.py demo "$$demo" "$$tmp/ref.nnv" --raw "$$tmp/ref.raw"; \
	    for ext in $$files; do test -s "$$tmp/ref.$$ext"; done; \
	    for ext in $$files; do mv "$$tmp/ref.$$ext" "$$base.$$ext"; done; \
	    rmdir "$$tmp"; trap - EXIT; \
	done
build/host/test_nnv: tests/host/test_nnv.c lib/nnv.h | host-nnv-fixtures
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
build/host/test_audio: tests/host/test_audio.c drivers/audioring.h lib/nnv.h | host-nnv-fixtures
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -g -DNNNIX_HOST -fsanitize=undefined -fno-sanitize-recover=undefined $< -o $@
# The shell and slide simulator pass temporary file names through NN_PATH_MAX
# (64 bytes). macOS's per-user TMPDIR alone can consume most of that limit.
ifeq ($(shell uname -s),Darwin)
host-test: export TMPDIR := /tmp
endif
# Also cross-build the seven SPI-installed tools so their NXE links are tested.
host-test: $(HOST_TESTS) build/bin/wget.elf $(MOVED:%=build/bin/%.nxe) $(GAMES:%=build/host/sim_%) build/host/sim_nsh build/host/sim_textutil build/host/sim_vox build/host/sim_voxdetail build/host/sim_voxmob build/host/sim_voxsetup
	@for t in $(filter-out build/host/test_vox_proto build/host/test_vox_world,$(HOST_TESTS)); do echo "== $$t"; (cd tests/host && ../../$$t) || exit 1; done
	@echo "== build/host/test_vox_proto"; build/host/test_vox_proto $(VOX_CAPTURES)
	@echo "== build/host/test_vox_world"; build/host/test_vox_world
	@if test -n "$(VOX_CAPTURE_DIR)"; then \
	    bin="$(VOX_CAPTURE_DIR)/capture.bin"; events="$(VOX_CAPTURE_DIR)/capture.events"; \
	    if ! test -s "$$bin" || ! test -s "$$events"; then \
	        echo "VOX_CAPTURE_DIR needs both capture.bin and capture.events" >&2; exit 1; \
	    fi; \
	    build/host/test_vox_proto "$$bin" "$$events" && build/host/test_vox_world "$$bin"; \
	fi
	@echo "== tests/host/test_build_config.py"; $(PYTHON) tests/host/test_build_config.py
	@echo "== tests/host/test_flash.py"; $(PYTHON) tests/host/test_flash.py
	@echo "== tests/host/test_lcd_capture.py"; $(PYTHON) tests/host/test_lcd_capture.py
	@echo "== tests/host/test_mknnv.py"; $(PYTHON) tests/host/test_mknnv.py
	@echo "== tests/host/test_mknnf.py"; $(PYTHON) tests/host/test_mknnf.py
	@echo "== tests/host/test_mknxe.py"; $(PYTHON) tests/host/test_mknxe.py build/bin/wget.elf
	@echo "== tests/host/test_mkslide.py"; $(PYTHON) tests/host/test_mkslide.py
	@echo "== tests/host/test_vox_client.py"; $(PYTHON) tests/host/test_vox_client.py
	@echo "== tests/host/test_mkvoxt.py"; $(PYTHON) tests/host/test_mkvoxt.py
	@echo "== exhaustive Vox classifier"; $(PYTHON) tools/mkvoxclass.py --check --cc "$(HOSTCC)"
	@echo "== exhaustive Vox extra geometry"; $(PYTHON) tools/mkvoxboxes.py --check --cc "$(HOSTCC)"
	@echo "== tests/host/test_mkvoxmodel.py"; $(PYTHON) tests/host/test_mkvoxmodel.py
	@echo "== tests/host/test_voxresource.py"; $(PYTHON) tests/host/test_voxresource.py
	@echo "== tests/host/test_vox_detail_sim.py"; $(PYTHON) tests/host/test_vox_detail_sim.py
	@echo "== Vox setup UI"; $(PYTHON) tests/host/test_vox_setup.py
	@echo "== tests/host/test_vox_mob_sim.py"; $(PYTHON) tests/host/test_vox_mob_sim.py
	@echo "== tests/host/test_mkvoxmob.py"; $(PYTHON) tests/host/test_mkvoxmob.py
	@echo "== tests/host/test_vox_mobs_sim.py"; $(PYTHON) tests/host/test_vox_mobs_sim.py
	@echo "== tests/host/test_vox_mob_transport.py"; $(PYTHON) tests/host/test_vox_mob_transport.py
	@echo "== tests/host/test_vox_fast.py"; $(PYTHON) tests/host/test_vox_fast.py
	@echo "== tests/host/test_games.py"; CLANG="$(CLANG)" $(PYTHON) tests/host/test_games.py
	@echo "== tests/host/test_video_browser.py"; $(PYTHON) tests/host/test_video_browser.py
	@echo "== tests/host/test_nsh.py"; $(PYTHON) tests/host/test_nsh.py
	@echo "== tests/host/test_textutil.py"; $(PYTHON) tests/host/test_textutil.py
	@echo "== tests/host/test_nnscreen.py"; $(PYTHON) tests/host/test_nnscreen.py
	@echo "== tests/host/test_nnremote.py"; $(PYTHON) tests/host/test_nnremote.py
	@echo "== tests/host/test_nnshare.py"; $(PYTHON) tests/host/test_nnshare.py
	@echo "== tests/host/test_nnupdate.py"; $(PYTHON) tests/host/test_nnupdate.py
	@echo "== tests/host/test_nntest.py"; $(PYTHON) tests/host/test_nntest.py

# Host tests compile and link multiple C sources in one compiler invocation.
# Track project headers conservatively rather than relying on incomplete lists
# in these recipes. A header edit now invalidates host binaries as well as ARM.
HOST_HEADERS := $(wildcard arch/nuc140/*.h bin/*.h boot/*.h drivers/*.h fs/*.h kernel/*.h lib/*.h net/*.h sdk/include/*.h third_party/littlefs/*.h user/*.h tests/host/*.h)
$(HOST_TESTS) $(GAMES:%=build/host/sim_%) build/host/sim_nsh build/host/sim_textutil build/host/sim_vox build/host/sim_voxdetail build/host/sim_voxmob build/host/sim_voxsetup: $(HOST_HEADERS) $(BUILD_RULES) build/.host-config


size: build/nnnix.bin programs
	$(SIZE) -A build/nnnix.elf
	$(PYTHON) tools/nnsize.py --group remote,wget --group play,wget

clean:
	rm -rf build

# Clang emits these alongside objects. Do not let implicit rules try to
# rebuild an included main_DATE.d through a fictitious main_DATE.d.o.
GENERATED_DEPS = $(OBJS:.o=.d) $(wildcard build/prog/*.d build/prog/user/*.d build/prog/lib/*.d build/boot/*.d)
$(GENERATED_DEPS): ;
-include $(GENERATED_DEPS)

-include $(HTTP_NXE_OBJ:.o=.d) $(MENU_NXE_OBJ:.o=.d)
