PWD = $(shell pwd)
obj-m += phy_mem.o
ifeq ($(KERNELRELEASE),)
	KNLDIR ?= /lib/modules/$(shell uname -r)/build
endif
ARM_LINUX_KERNEL := $(KNLDIR)
KO ?= $(PWD)
GEN ?= $(PWD)

.PHONY: default clean install uninstall

default:
	@if [ -d "$(ARM_LINUX_KERNEL)" ]; then \
		$(MAKE) -C "$(ARM_LINUX_KERNEL)" M=$(PWD) modules; \
		if [ $$? -eq 0 ]; then \
			[ -d "$(KO)" ] && cp phy_mem.ko "$(KO)"; \
			echo "-- Built: \033[1mphy_mem\033[0m"; \
		else \
			echo "\033[1;33mWarning\033[0m: phy_mem build break!"; \
			exit 1; \
		fi; \
	else \
		echo "$(ARM_LINUX_KERNEL) doesn't exist!"; \
		exit 1; \
	fi
	@if [ "$(OS)" = "Linux" ]; then \
		mkdir -p "$(GEN)"; \
		gcc -g -Wall -Wextra ./test.c -o "$(GEN)/test_phm2f.exe"; \
	fi

install:
	@if lsmod | awk '$$1 == "phy_mem" { found = 1 } END { exit !found }'; then \
		echo "phy_mem already loaded"; \
	else \
		sudo insmod phy_mem.ko; \
	fi

uninstall:
	@if lsmod | awk '$$1 == "phy_mem" { found = 1 } END { exit !found }'; then \
		sudo rmmod phy_mem; \
	fi

clean:
	@if [ -d "$(ARM_LINUX_KERNEL)" ]; then $(MAKE) -C "$(ARM_LINUX_KERNEL)" M=$(PWD) clean; fi
	@if lsmod | grep -q phy_mem; then sudo rmmod phy_mem; fi;
	@rm -f "$(GEN)/test_phm2f.exe"
