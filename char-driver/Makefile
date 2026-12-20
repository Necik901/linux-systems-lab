# SPDX-License-Identifier: MIT
#
# Builds two things:
#   chardev_demo.ko       kernel module, compiled by kbuild (reads ./Kbuild)
#   tests/test_chardev    userspace test program
#
# KDIR may be overridden for cross / custom header trees:
#   make KDIR=/lib/modules/$(uname -r)/build

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(CURDIR)
CC   ?= cc
CFLAGS ?= -O2 -g
WARN := -Wall -Wextra -Wpedantic -Wshadow

.PHONY: all module test clean

all: module tests/test_chardev

module:
	@test -d "$(KDIR)" || { \
		echo "kernel build dir not found: $(KDIR)"; \
		echo "install linux-headers-$$(uname -r) first"; \
		exit 1; \
	}
	$(MAKE) -C "$(KDIR)" M="$(PWD)" modules

tests/test_chardev: tests/test_chardev.c chardev_uapi.h
	$(CC) $(CFLAGS) $(WARN) -I. -o $@ $<

# One-shot smoke test: build, insmod, run the userspace tests, rmmod.
test: all
	sudo ./test.sh

clean:
	@if [ -d "$(KDIR)" ]; then $(MAKE) -C "$(KDIR)" M="$(PWD)" clean; fi
	rm -f tests/test_chardev
