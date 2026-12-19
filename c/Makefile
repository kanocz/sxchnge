CFLAGS = -O2 -Wall -Wextra -std=c11

# "make ENCRYPTION=1" builds AES support in; it needs OpenSSL libcrypto.
# Objects of the other mode are not rebuilt by themselves: switch with "make -B".
ifeq ($(ENCRYPTION),1)
CFLAGS += -DSX_ENCRYPTION $(shell pkg-config --cflags libcrypto 2>/dev/null)
LDLIBS = $(shell pkg-config --libs libcrypto 2>/dev/null || echo -lcrypto)
endif

# "make -B SAN=address,undefined test" and "make -B SAN=thread test" run the
# tests under sanitizers; rebuild with "make -B" afterwards.
ifneq ($(SAN),)
CFLAGS += -g -fsanitize=$(SAN) -fno-sanitize-recover=undefined
endif

DESTDIR?=/
PREFIX?=/usr

.PHONY: all test install evp-alloc-check

all: libsxchnge.a

libsxchnge.a: sxchnge.o crc32.o
	ar rcs libsxchnge.a sxchnge.o crc32.o

sxchnge.o: sxchnge.h sxudp.h

test: libsxchnge.a test.c test-addrs.c test-udp.c sxudp.h test-udp-gen.c sxudp_gen.h
	$(CC) $(CFLAGS) -o sxtest test.c libsxchnge.a $(LDLIBS) -lpthread
	./sxtest
	$(CC) $(CFLAGS) -o sxtest-addrs test-addrs.c libsxchnge.a $(LDLIBS)
	./sxtest-addrs
ifeq ($(ENCRYPTION),1)
	$(CC) $(CFLAGS) -o sxtest-udp test-udp.c libsxchnge.a $(LDLIBS)
	./sxtest-udp
	$(CC) $(CFLAGS) -o sxtest-udp-gen test-udp-gen.c $(LDLIBS)
	./sxtest-udp-gen
endif

install: all
	install -d -m 0755 ${DESTDIR}${PREFIX}/lib ${DESTDIR}${PREFIX}/include
	install -c -m 0644 libsxchnge.a ${DESTDIR}${PREFIX}/lib
	install -c -m 0644 sxchnge.h sxudp.h sxudp_gen.h ${DESTDIR}${PREFIX}/include

# Gate for the UDP mode: OpenSSL must not allocate per packet. Needs libcrypto
# whatever ENCRYPTION is.
evp-alloc-check: evp-alloc-check.c
	$(CC) $(CFLAGS) $(shell pkg-config --cflags libcrypto 2>/dev/null) -o evp-alloc-check evp-alloc-check.c $(shell pkg-config --libs libcrypto 2>/dev/null || echo -lcrypto)
	./evp-alloc-check
