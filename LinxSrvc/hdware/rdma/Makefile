CUR := $(shell pwd)
ifeq ($(strip $(GEN)),)
GEN := $(CUR)/../bin
endif
ABS_GEN := $(abspath $(GEN))
RDMA=$(shell echo $(shell pwd) | awk -F '/' '{print $$NF}')
FILES := $(wildcard *.c)
TARGETS := $(patsubst %.c,%,$(FILES))
CC ?= gcc
CFLAGS ?= -g -Wall -Wextra
LDLIBS := -lrdmacm -libverbs
# Compile/link probe: rdma_cma.h, verbs.h and both libraries must be present.
RDMA_PROBE := printf '\#include <rdma/rdma_cma.h>\n\#include <infiniband/verbs.h>\nint main(void){return 0;}\n' | $(CC) -x c - $(LDLIBS) -o /dev/null

define FILE_TARGET
$(RDMA)_$(1): $(2)
	@if ! $(RDMA_PROBE) >/dev/null 2>&1; then \
		echo "\033[1;33mWarning\033[0m: RDMA headers/libs not found, skip $(RDMA)_$(1)"; \
	else \
		mkdir -p $(ABS_GEN) && \
		$(CC) $(CFLAGS) -o $(ABS_GEN)/$(RDMA)_$(1).exe $(2) $(LDLIBS) && \
		echo "-- Built: \033[1m$(RDMA)_$(1)\033[0m"; \
	fi
endef

$(foreach file,$(FILES), \
	$(eval $(call FILE_TARGET,$(basename $(file)),$(file))) \
)

all: $(addprefix $(RDMA)_,$(TARGETS))
	@echo "All targets processed: $(addprefix $(RDMA)_,$(TARGETS))"

.PHONY: all $(addprefix $(RDMA)_,$(TARGETS))

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

env:
	@if command -v apt >/dev/null 2>&1; then \
		echo "Fetching RDMA dependencies..."; \
		if [ "$$(id -u)" -ne 0 ]; then \
			echo "\033[1;33mWarning\033[0m: Must be superuser to continue."; \
		fi; \
		$(CUR)/set_sw-rxe.sh; \
	fi

clean:
	@rm -rvf $(ABS_GEN)/$(RDMA)_*.exe *.o
