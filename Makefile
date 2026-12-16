PROFILE ?= pectin
BOARD ?= pi5-usb
export PECTIN_GRAPHICS_DIAGNOSTICS ?= 0
ifneq ($(PECTIN_GRAPHICS_DIAGNOSTICS),0)
ifneq ($(PECTIN_GRAPHICS_DIAGNOSTICS),1)
$(error PECTIN_GRAPHICS_DIAGNOSTICS must be 0 or 1)
endif
endif
export PECTIN_INPUTS ?= $(CURDIR)/inputs
export PECTIN_BOARD := $(BOARD)
export PECTIN_PROFILE := $(PROFILE)
ifeq ($(BOARD),pi5-usb)
OUTPUT_BASE := $(CURDIR)/build
export PECTIN_CMDLINE := $(PECTIN_INPUTS)/cmdline.txt
else ifeq ($(BOARD),cm5-nvme)
OUTPUT_BASE := $(CURDIR)/build/cm5-nvme
export PECTIN_CMDLINE := $(PECTIN_INPUTS)/cm5-nvme/cmdline.txt
else
$(error BOARD must be pi5-usb or cm5-nvme)
endif
ifeq ($(PROFILE),compat)
export PECTIN_OUTPUT := $(OUTPUT_BASE)/compat
PLUGIN := RavynV3DMetal
else ifeq ($(PROFILE),pectin)
export PECTIN_OUTPUT := $(OUTPUT_BASE)/output
PLUGIN := PectinMetal
else
$(error PROFILE must be pectin or compat)
endif

BUNDLE := $(PECTIN_OUTPUT)/Library/GPUBundles/$(PLUGIN).bundle
.PHONY: all runtime graphics mesa timebase verify test test-drivers test-metal test-wifi
all: runtime
runtime: check-board graphics timebase
	python3 -B kernel/build.py
	python3 -B tests/runtime.py

.PHONY: check-board
check-board:
	@test -s "$(PECTIN_CMDLINE)" || { echo "Missing $(BOARD) root selection in $(PECTIN_CMDLINE)" >&2; exit 1; }

graphics: mesa
	bash graphics/build.sh
	python3 -B graphics/metal/build.py

mesa:
	bash third_party/mesa/build.sh

timebase:
	bash third_party/tf-a/build.sh

verify:
	python3 -B tests/runtime.py

test: verify test-notices test-fileset test-drivers test-wifi test-metal test-graphics test-hevc test-boot

.PHONY: test-notices
test-notices:
	python3 -B -m unittest discover -s tests -p test_notices.py

.PHONY: test-boot
test-boot:
	python3 -B tests/test_boot.py

.PHONY: test-fileset
test-fileset:
	python3 -B -m unittest discover -s tests -p test_fileset.py
	python3 -B -m unittest discover -s tests -p test_bindings.py
	python3 -B -m unittest discover -s tests -p test_tree.py

.PHONY: test-graphics test-hevc
test-graphics:
	bash tests/graphics.sh

test-hevc:
	mkdir -p build/tests/hevc
	cmp drivers/video/hevcfe.h media/hevc/lib/hevcfe.h
	xcrun clang -std=c11 -O2 -Wall -Wextra -Werror tests/hevc/layout.c drivers/video/hevc_layout.c -o build/tests/hevc/layout
	build/tests/hevc/layout
	xcrun clang -std=c11 -O2 -Wall -Werror -Wl,-dead_strip tests/hevc/contexts.c -o build/tests/hevc/contexts
	build/tests/hevc/contexts > build/tests/hevc/commands.bin
	echo "54275254834fd5f567a91b9a421090b597b3dc8b226cddf354bf04d9a8e46d1d  build/tests/hevc/commands.bin" | shasum -c
	xcrun clang -O2 -fobjc-arc tests/hevc/sand.m media/hevc/src/sand.c -o build/tests/hevc/sand -framework Foundation -framework CoreVideo -framework CoreFoundation -framework QuartzCore
	build/tests/hevc/sand 4000 check

test-drivers:
	bash tests/drivers.sh

test-wifi:
	bash tests/wifi.sh

.PHONY: test-slice
test-slice:
	mkdir -p build/tests/metal
	xcrun clang++ -std=c++20 -Wall -Wextra -Werror tests/metal/test_slice.cpp -o build/tests/metal/test-slice
	build/tests/metal/test-slice

test-metal: test-slice
	bash tests/metal.sh "$(BUNDLE)/Contents/MacOS/$(PLUGIN)"

.PHONY: test-cpu
test-cpu:
	python3 -B tests/cpu/run.py
