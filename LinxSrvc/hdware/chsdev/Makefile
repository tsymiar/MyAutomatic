PWD = $(shell pwd)
obj-m += chsdev.o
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
			[ -d "$(KO)" ] && cp chsdev.ko "$(KO)"; \
			echo "-- Built: \033[1mchsdev\033[0m"; \
		else \
			echo "\033[1;33mWarning\033[0m: chsdev build break!"; \
			exit 1; \
		fi; \
	else \
		echo "$(ARM_LINUX_KERNEL) doesn't exist!"; \
		exit 1; \
	fi

install:
	@if lsmod | awk '$$1 == "chsdev" { found = 1 } END { exit !found }'; then \
		echo "chsdev already loaded"; \
	else \
		sudo insmod chsdev.ko; \
	fi

uninstall:
	@if lsmod | awk '$$1 == "chsdev" { found = 1 } END { exit !found }'; then \
		sudo rmmod chsdev; \
	fi

clean:
	@if [ -d "$(ARM_LINUX_KERNEL)" ]; then $(MAKE) -C "$(ARM_LINUX_KERNEL)" M=$(PWD) clean; fi
	@if lsmod | grep -q chsdev; then sudo rmmod chsdev; fi;
	@rm -fr .tmp_*
