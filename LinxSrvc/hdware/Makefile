PWD = $(shell pwd)
ifeq ($(strip $(GEN)),)
GEN = $(PWD)/../bin
endif
ifeq ($(strip $(KO)),)
KO = $(PWD)/../kos
endif
OS = $(shell uname -s)
ifeq ($(strip $(BUILD)),)
BUILD = /lib/modules/$(shell uname -r)/build
endif
CC ?= gcc
CFLAGS ?= -g -Wall -Wextra
define Built
  @echo "-- Built: \033[1m$1\033[0m"
endef
define BuildWarning
  echo "\033[1;33mWarning\033[0m: $1 build break!"
endef
export GEN KO Built OS
# chsdev / virtex / phm2f have the same names as the real directories; without .PHONY, make will treat them as up-to-date and skip the rules
.PHONY: all chsdev virtex phm2f RDMA null chigpio mes909 dirty chstest image video pipefifo clean
null:
	@echo "\033[7;41m$(shell uname -a)\033[0m"
chigpio:
	@mkdir -p "$(GEN)" || true
	@$(CC) $(CFLAGS) -DGPIO test.c -o "$(GEN)/chigpio" && $(call Built,$@) || $(call BuildWarning,$@)
mes909:
	@mkdir -p "$(GEN)" || true
	@$(CC) $(CFLAGS) -std=gnu99 -DME9S test.c -o "$(GEN)/mes909" && $(call Built,$@) || $(call BuildWarning,$@)
dirty:
	@mkdir -p "$(GEN)" || true
	@$(CC) -g -pthread dirtyc0w.c -o "$(GEN)/dirtyhack" -Wno-int-conversion -Wno-pointer-to-int-cast && $(call Built,$@) || $(call BuildWarning,$@)
chsdev:
	@if [ -d "$(BUILD)" ]; then \
		$(MAKE) -C chsdev KNLDIR=$(BUILD) && $(call Built,$@) || $(call BuildWarning,$@); \
	else \
		echo "$(BUILD) doesn't exist!"; \
	fi
virtex:
	@if [ -d "$(BUILD)" ]; then \
		$(MAKE) -C virtex KNLDIR=$(BUILD) && $(call Built,$@) || $(call BuildWarning,$@); \
	else \
		echo "$(BUILD) doesn't exist!"; \
	fi
RDMA:
	@$(MAKE) -C rdma env || echo "\033[1;33mWarning\033[0m: RDMA env fail!"
	@$(MAKE) -C rdma all -j4 && $(call Built,$@) || $(call BuildWarning,$@)
chstest:
	@mkdir -p "$(GEN)" || true
	@$(CC) $(CFLAGS) -DDRIVER test.c -o "$(GEN)/chstest" && $(call Built,$@) || $(call BuildWarning,$@)
phm2f:
	@if [ -d "$(BUILD)" ]; then \
		$(MAKE) -C phm2f KNLDIR=$(BUILD) && $(call Built,$@) || $(call BuildWarning,$@); \
	else \
		echo "$(BUILD) doesn't exist!"; \
	fi
image:
	@mkdir -p "$(GEN)" || true
	@$(CC) $(CFLAGS) -DSNAP test.c linuxsnap.c -o "$(GEN)/imgfilesnap.exe" && $(call Built,$@) || $(call BuildWarning,$@)
video:
	@mkdir -p "$(GEN)" || true
	@$(CC) $(CFLAGS) -DVIDEO test.c routine.c -lm -o "$(GEN)/VideoCapture" && $(call Built,$@) || $(call BuildWarning,$@)
pipefifo:
	@mkdir -p "$(GEN)" || true
	@$(CC) $(CFLAGS) -DPIPE_FIFO test.c -o "$(GEN)/pipefifo" && $(call Built,$@) || $(call BuildWarning,$@)
all:
	@$(MAKE) null || true
	@echo "\033[4;3mMaking chip's gpio\033[0m"
	@$(MAKE) chigpio || true
	@echo "\033[4;3mMaking mes909\033[0m"
	@$(MAKE) mes909 || true
	@echo "\033[4;3mMaking dirty hack\033[0m"
	@$(MAKE) dirty || true
ifneq ($(OS), )
	@echo "\033[4;3mMaking $(OS) drivers\033[0m"
	@if [ -d "$(BUILD)" ]; then \
		$(MAKE) -C chsdev KNLDIR=$(BUILD) || $(call BuildWarning,chsdev); \
	else \
		echo "$(BUILD) doesn't exist, skip chsdev"; \
	fi
	@if [ -d "$(BUILD)" ]; then \
		$(MAKE) -C virtex KNLDIR=$(BUILD) || $(call BuildWarning,virtex); \
	else \
		echo "$(BUILD) doesn't exist, skip virtex"; \
	fi
	@$(MAKE) RDMA || true
	@if [ -d "$(BUILD)" ]; then \
		$(MAKE) -C phm2f KNLDIR=$(BUILD) || $(call BuildWarning,phm2f); \
	else \
		echo "$(BUILD) doesn't exist, skip phm2f"; \
	fi
	@$(MAKE) chstest || true
ifeq ($(OS), Linux)
	@echo "\033[4;3mMaking v4l2 tools\033[0m"
	@$(MAKE) image || true
	@$(MAKE) video || true
endif
endif
	@echo "\033[4;3mMaking pipe & fifo\033[0m"
	@$(MAKE) pipefifo || true
clean:
	@rm -rf "$(GEN)/chigpio"* "$(GEN)/mes909"* "$(GEN)/dirtyhack"* "$(GEN)/chstest"*
	@rm -rf "$(GEN)/VideoCapture"* "$(GEN)/imgfilesnap"* "$(GEN)/pipefifo"*
	@rm -rf "$(GEN)/rdma_"*.exe "$(GEN)/test_phm2f"*
ifeq ($(shell uname), Linux)
	@$(MAKE) -C chsdev clean || true
	@$(MAKE) -C virtex clean || true
	@$(MAKE) -C phm2f clean || true
	@$(MAKE) -C rdma clean || true
endif
	@find chsdev phm2f virtex rdma -maxdepth 1 -type f \( -name '*.o' -o -name '*.ko' -o -name '*.mod' -o -name '*.mod.c' -o -name '.*.cmd' -o -name 'Module.symvers' -o -name 'modules.order' -o -name '.tmp_*' -o -name '*.symvers' -o -name 'compile_commands.json' \) -delete
	@rm -f "$(KO)/chsdev.ko" "$(KO)/virtexdrv.ko" "$(KO)/phy_mem.ko"
	@rm -f *.o *.mod.c Module.symvers modules.order .tmp_*
