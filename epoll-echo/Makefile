# SPDX-License-Identifier: MIT
#
#   make            build ./echo_server
#   make test       start the server on $(PORT), run the Python integration tests
#   make clean

CC      ?= cc
CFLAGS  ?= -O2 -g
WARN    := -Wall -Wextra -Wpedantic -Wshadow
PYTHON  ?= python3
PORT    ?= 19000

.PHONY: all test clean

all: echo_server

echo_server: echo_server.c
	$(CC) -std=c11 $(CFLAGS) $(WARN) -o $@ $<

test: echo_server
	@./echo_server $(PORT) >/tmp/echo_server_test.log 2>&1 & pid=$$!; \
	$(PYTHON) ./tests/test_echo.py 127.0.0.1 $(PORT); rc=$$?; \
	kill -TERM $$pid 2>/dev/null; wait $$pid 2>/dev/null; \
	cat /tmp/echo_server_test.log; \
	exit $$rc

clean:
	rm -f echo_server
