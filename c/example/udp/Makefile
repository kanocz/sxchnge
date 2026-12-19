# -fno-strict-aliasing: the generated parser hands each handler a const T * that points into the receive buffer
CFLAGS = -O2 -Wall -Wextra -std=c11 -fno-strict-aliasing $(shell pkg-config --cflags libcrypto 2>/dev/null)

# the UDP mode exists only with encryption: build the library with ENCRYPTION=1
LDLIBS = $(shell pkg-config --libs libcrypto 2>/dev/null || echo -lcrypto)

.PHONY: all

all: udp-node udp-ctl

udp-node: udp-node.o
	gcc -o udp-node udp-node.o $(LDLIBS)

udp-ctl: udp-ctl.o ../../libsxchnge.a
	gcc -o udp-ctl udp-ctl.o ../../libsxchnge.a $(LDLIBS)

udp-node.o: ../../sxudp.h ../../sxudp_gen.h
udp-ctl.o: ../../sxchnge.h
