CUR := $(shell pwd)
ifeq ($(strip $(GEN)),)
GEN := $(CUR)/../bin
endif
ABS_GEN := $(abspath $(GEN))
RDMA=$(shell echo $(shell pwd) | awk -F '/' '{print $$NF}')
FILES := $(wildcard *.c)
TARGETS := $(patsubst %.c,%,$(FILES))
CFLAGS ?= -g -Wall -Wextra
LDLIBS := -lrdmacm -libverbs

define FILE_TARGET
$(RDMA)_$(1): $(2)
	@mkdir -p $(ABS_GEN)
	@$(CC) $(CFLAGS) -o $(ABS_GEN)/$(RDMA)_$(1).exe $(2) $(LDLIBS)
	@echo "-- Built: \033[1m$(RDMA)_$(1)\033[0m"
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
