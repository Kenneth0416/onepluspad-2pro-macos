# SPDX-License-Identifier: BSD-2-Clause-Patent
CORE ?= ../..
OUT ?= build
QRTR := $(CORE)/drivers/soc/power/Sm8750Power
SOURCES := Cellular.c CellularControl.c CellularWda.c CellularMux.c CellularUplink.c CellularWDS.c CellularGlink.c CellularMpssEdge.c CellularMap.c $(QRTR)/QcomSmem.c $(QRTR)/QcomQrtr.c $(QRTR)/QcomGlink.c
UNITS := $(notdir $(SOURCES:.c=.o))
SERVICE_SOURCES := CellularSms.c CellularWms.c CellularVoice.c CellularInbox.c CellularService.c CellularRuntime.c
USER_SOURCES := $(SOURCES) $(SERVICE_SOURCES)
BSD_SOURCES := CellularBSD.c CellularInterface.c CellularHost.c CellularController.c CellularMailbox.c CellularTelephony.c CellularModem.c
BSD_HEADERS := $(BSD_SOURCES:.c=.h) CellularIpa.h
PROVIDER_SOURCES := $(USER_SOURCES) CellularIpa.c $(BSD_SOURCES)
PROVIDER_UNITS := $(notdir $(PROVIDER_SOURCES:.c=.o))
USER_UNITS := $(notdir $(USER_SOURCES:.c=.o))
USER_HEADERS := CellularSms.h CellularWms.h CellularWmsInternal.h CellularVoice.h CellularInbox.h CellularService.h CellularRuntime.h
HEADERS := Cellular.h CellularControl.h CellularWda.h CellularMux.h CellularUplink.h CellularWDS.h CellularWDSInternal.h CellularGlink.h CellularMpssEdge.h CellularMap.h $(QRTR)/QcomSmem.h $(QRTR)/QcomQrtr.h $(QRTR)/QcomGlink.h
FLAGS := -std=c11 -Wall -Wextra -Werror -I$(QRTR) -I.
DARWIN_CC ?= clang
DARWIN_CXX ?= clang++
DARWIN_LD ?= ld64.lld
DARWIN_AR ?= llvm-ar
LLVM_LINK ?= llvm-link
ARCH ?= arm64
SDKROOT ?= $(shell xcrun --sdk macosx --show-sdk-path)
NAME := libSm8750Cellular.dylib
HOST_FLAGS := $(FLAGS) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all

.PHONY: macos cross kernel iokit bsd provider test

# Production build includes the native SystemConfiguration adapter.
macos:
	mkdir -p "$(OUT)/macos-$(ARCH)"
	$(DARWIN_CC) -arch $(ARCH) -mmacosx-version-min=14.0 -isysroot "$(SDKROOT)" \
		$(FLAGS) -D_DARWIN_C_SOURCE -fblocks -O2 -dynamiclib $(USER_SOURCES) CellularNetwork.c CellularAddress.c CellularConfig.c CellularClient.c \
		-framework CoreFoundation -framework SystemConfiguration \
		-Wl,-dead_strip,-install_name,@rpath/$(NAME) -Wl,-exported_symbol,'_cell_*' \
		-o "$(OUT)/macos-$(ARCH)/$(NAME)"
	$(DARWIN_CC) -arch $(ARCH) -mmacosx-version-min=14.0 -isysroot "$(SDKROOT)" \
		$(FLAGS) -D_DARWIN_C_SOURCE -fblocks -O2 -Wl,-dead_strip CellularNetd.c \
		CellularNetwork.c CellularAddress.c CellularConfig.c $(SOURCES) \
		-framework CoreFoundation -framework SystemConfiguration \
		-o "$(OUT)/macos-$(ARCH)/org.pjz110.cellular.network"
	cp org.pjz110.cellular.network.plist "$(OUT)/macos-$(ARCH)/"

# A Darwin libc include tree enables the address adapter in SDK-free builds.
ifneq ($(strip $(DARWIN_INCLUDES)),)
USER_UNITS += CellularAddress.o CellularClient.o
$(OUT)/%/CellularClient.o: CellularClient.c CellularTelephony.h
	mkdir -p "$(@D)"
	$(DARWIN_CC) -target $*-apple-macos14.0 -O2 $(FLAGS) -D_DARWIN_C_SOURCE $(DARWIN_INCLUDES) -c $< -o "$@"
$(OUT)/%/CellularAddress.o: CellularAddress.c CellularAddress.h $(HEADERS)
	mkdir -p "$(@D)"
	$(DARWIN_CC) -target $*-apple-macos14.0 -O2 $(FLAGS) -D_DARWIN_C_SOURCE $(DARWIN_INCLUDES) -c $< -o "$@"
endif

# LLVM cross-link against an external Darwin libSystem.tbd. No SDK frameworks.
cross: $(OUT)/arm64e/libSm8750Cellular.a $(OUT)/arm64/$(NAME)

# Compile the portable client and its existing transports once per architecture.
define compile_unit
$(OUT)/%/$(notdir $(1:.c=.o)): $(1) $(HEADERS) $(USER_HEADERS)
	mkdir -p "$$(@D)"
	$$(DARWIN_CC) -target $$*-apple-macos14.0 -ffreestanding -O2 $$(FLAGS) -c $$< -o "$$@"
endef
$(foreach src,$(USER_SOURCES),$(eval $(call compile_unit,$(src))))

# KERNEL selects the existing GLINK memory barriers on the edge owner's side.
kernel: $(OUT)/kernel/arm64e/libSm8750CellularMPSS.a $(OUT)/kernel/arm64/libSm8750CellularMPSS.a

KERNEL_FLAGS := -ffreestanding -DKERNEL -O2 $(FLAGS) -Wframe-larger-than=2048 -fno-unwind-tables -mno-red-zone

# Keep protocol sources freestanding. Only the DLIL and kernel control
# adapters depend on XNU headers. The optional provider target links LLVM
# bitcode to a single relocatable object, never a signed kernel collection.
define kernel_unit
$(OUT)/kernel/%/$(notdir $(1:.c=.o)): $(1) $(HEADERS) $(USER_HEADERS) $(BSD_HEADERS) Makefile
	mkdir -p "$$(@D)"
	$$(DARWIN_CC) -target $$*-apple-macos26.0 $$(KERNEL_FLAGS) $(if $(filter $(1),$(BSD_SOURCES)),-fblocks -Wno-deprecated-declarations $$(KERNEL_CPPFLAGS)) -c $$< -o "$$@"
$(OUT)/kernel/%/$(notdir $(1:.c=.bc)): $(1) $(HEADERS) $(USER_HEADERS) $(BSD_HEADERS) Makefile
	mkdir -p "$$(@D)"
	$$(DARWIN_CC) -target $$*-apple-macos26.0 $$(KERNEL_FLAGS) $(if $(filter $(1),$(BSD_SOURCES)),-fblocks -Wno-deprecated-declarations $$(KERNEL_CPPFLAGS)) -emit-llvm -c $$< -o "$$@"
endef
$(foreach src,$(PROVIDER_SOURCES),$(eval $(call kernel_unit,$(src))))

$(OUT)/kernel/%/libSm8750CellularMPSS.a: $(addprefix $(OUT)/kernel/%/,$(UNITS))
	$(DARWIN_AR) --format=darwin rcsD "$@" $^

bsd: $(OUT)/kernel/$(ARCH)/libSm8750CellularBSD.a

$(OUT)/kernel/%/libSm8750CellularBSD.a: $(addprefix $(OUT)/kernel/%/,$(PROVIDER_UNITS))
	$(DARWIN_AR) --format=darwin rcsD "$@" $^

provider: $(OUT)/kernel/$(ARCH)/Sm8750Cellular.o

$(OUT)/kernel/%/Sm8750Cellular.o: $(addprefix $(OUT)/kernel/%/,$(PROVIDER_UNITS:.o=.bc))
	$(LLVM_LINK) $^ -o "$(@D)/Sm8750Cellular.bc"
	$(DARWIN_CC) -target $*-apple-macos26.0 -ffreestanding -O2 -Werror -Wframe-larger-than=2048 -fno-unwind-tables -mno-red-zone -c "$(@D)/Sm8750Cellular.bc" -o "$@"

# Shared with the IOKit archive. Retain incremental compilation products.
.SECONDARY:

# Use the provider's public kernel headers and generated IIG includes.
iokit: $(OUT)/kernel/$(ARCH)/libSm8750CellularIOKit.a

$(OUT)/kernel/%/libSm8750CellularIOKit.a: $(OUT)/kernel/%/libSm8750CellularMPSS.a CellularMapIOKit.cpp CellularMapIOKit.h
	$(DARWIN_CXX) -target $*-apple-macos26.0 -std=gnu++20 -DKERNEL -ffreestanding \
		-fapple-kext -fblocks -fno-rtti -fno-exceptions -O2 -Wall -Wextra -Werror \
		-Wframe-larger-than=2048 $(KERNEL_CPPFLAGS) -c CellularMapIOKit.cpp -o "$(@D)/CellularMapIOKit.o"
	$(DARWIN_AR) --format=darwin rcsD "$@" $(addprefix $(@D)/,$(UNITS)) "$(@D)/CellularMapIOKit.o"

$(OUT)/arm64e/libSm8750Cellular.a: $(addprefix $(OUT)/arm64e/,$(USER_UNITS))
	$(DARWIN_AR) --format=darwin rcsD "$@" $^

$(OUT)/arm64/$(NAME): $(addprefix $(OUT)/arm64/,$(USER_UNITS)) $(SYSTEM_TBD)
	test -f "$(SYSTEM_TBD)"
	$(DARWIN_LD) -arch arm64 -platform_version macos 14.0 14.0 -dylib \
		-dead_strip -install_name @rpath/$(NAME) -exported_symbol '_cell_*' \
		-o "$@" $^

test:
	mkdir -p "$(OUT)/tests"
	$(CC) $(HOST_FLAGS) $(USER_SOURCES) tests/status.c -o "$(OUT)/tests/status"
	"$(OUT)/tests/status"
	$(CC) $(HOST_FLAGS) CellularSms.c tests/sms.c -o "$(OUT)/tests/sms"
	"$(OUT)/tests/sms"
	$(CC) $(HOST_FLAGS) CellularSms.c CellularWms.c tests/wms.c -o "$(OUT)/tests/wms"
	"$(OUT)/tests/wms"
	$(CC) $(HOST_FLAGS) CellularVoice.c tests/voice.c -o "$(OUT)/tests/voice"
	"$(OUT)/tests/voice"
	$(CC) $(HOST_FLAGS) $(USER_SOURCES) tests/service.c -o "$(OUT)/tests/service"
	"$(OUT)/tests/service"
	$(CC) $(HOST_FLAGS) CellularInbox.c CellularSms.c CellularWms.c tests/inbox.c -o "$(OUT)/tests/inbox"
	"$(OUT)/tests/inbox"
	$(CC) $(HOST_FLAGS) CellularSms.c CellularWms.c tests/receipts.c -o "$(OUT)/tests/receipts"
	"$(OUT)/tests/receipts"
	$(CC) $(HOST_FLAGS) $(SOURCES) tests/glink.c -o "$(OUT)/tests/glink"
	"$(OUT)/tests/glink"
	$(CC) $(HOST_FLAGS) $(USER_SOURCES) tests/edge.c -o "$(OUT)/tests/edge"
	"$(OUT)/tests/edge"
	$(CC) $(HOST_FLAGS) $(SOURCES) tests/wds.c -o "$(OUT)/tests/wds"
	"$(OUT)/tests/wds"
	$(CC) $(HOST_FLAGS) $(SOURCES) tests/wda.c -o "$(OUT)/tests/wda"
	"$(OUT)/tests/wda"
	$(CC) $(HOST_FLAGS) $(SOURCES) tests/map5.c -o "$(OUT)/tests/map5"
	"$(OUT)/tests/map5"
	$(CC) $(HOST_FLAGS) $(SOURCES) tests/mux.c -o "$(OUT)/tests/mux"
	"$(OUT)/tests/mux"
	$(CC) $(HOST_FLAGS) $(SOURCES) CellularIpa.c tests/uplink.c tests/ipa.c -o "$(OUT)/tests/uplink"
	"$(OUT)/tests/uplink"
	$(CC) $(HOST_FLAGS) -Itests $(SOURCES) CellularNetwork.c tests/network.c -o "$(OUT)/tests/network"
	"$(OUT)/tests/network"
