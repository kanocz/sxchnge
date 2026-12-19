# sxchnge
Easy exchange struct and plain data via TCP or UDP between golang and C

This branch speaks protocol 2.0, described in [PROTOCOL.md](PROTOCOL.md). It does not talk to protocol 1.1 (branch `master`, tags v1.x): update both ends of a connection together.

Over TCP the two sides keep a connection. Over UDP every message is one encrypted datagram, without a connection: see [UDP](#udp).

The handshake on connect compares the protocol version, `MaxSize` and the list of datatypes. With a key it also proves that both sides have the same key, and every message is encrypted and authenticated with AES-256-GCM.

## Key

Set `AESKey` to the same value on both sides: 16, 24 or 32 random bytes in hex, for example from `openssl rand -hex 32`. Not a password: a recorded handshake lets somebody test guesses offline.

With a key, somebody in the network path who does not have it cannot connect, read a message or replay a recorded session. A message that was changed, added, repeated, reordered or dropped from the middle of a session makes the receiver close the connection. A wrong key fails in `Connect`, `ListenOne` (through `onError`), `SXConnect` and `SXAccpet`.

Not covered:

- The length of every message is visible, and the type table goes in the clear.
- There is no forward secrecy: somebody who gets the key later reads the sessions recorded before.
- A peer that has the key is trusted completely, and the handshake does not tell one holder of the key from another. Somebody in the path can connect a client to another server with the same key and the same types. Use one key for one link.
- Somebody in the path can close the connection early. The last messages are then lost, and the receiver sees the same as when the sender closes.

Without a key the connection is in the clear with a CRC per message, and anybody who can reach the port can connect.

The C version is built without encryption by default and then has no dependencies. Build it with `make ENCRYPTION=1` (the compiler flag `-DSX_ENCRYPTION`) to get AES support; that build uses OpenSSL libcrypto, link your program with `-lcrypto`.

## Rules for both versions

- The handshake fails unless both sides have the same `MaxSize`, the same types (which of the 256 are defined, their `SizeBytes` and `FixedSize`) and the same encryption setting.
- `SizeBytes` of a type: `-1` fixed size of `FixedSize` bytes, `0` no data, `1` to `4` a size header of that many bytes. A buffer of another length than `FixedSize`, and a non-empty buffer for a type without data, are errors.
- `MaxSize` limits the data of one message in both directions. With zero only messages without data pass.
- A connection that receives nothing for `ReadTimeout` is closed. Send a ping type more often than that to keep it open.
- `KeepAlive` is the idle time before the first TCP keep-alive probe and the interval between probes. Zero turns keep-alive off.
- A zero `ReadTimeout`, `WriteTimeout` or `ConnectTimeout` means no limit. The handshake is the exception: with a zero `ReadTimeout` or `WriteTimeout` its reads and writes get 10 s, so a peer that connects and says nothing does not hold a server forever.
- After a failed read or write the stream is in the middle of a message. Close the connection and open a new one.
- Everything the library puts on the wire is little-endian on every host. The data of a message goes as the program gives it: a struct sent as it is needs the same layout and byte order on both sides.

## Go

```go
c := sxchange.Connection{MaxSize: 1024, ReadTimeout: 3 * time.Second, WriteTimeout: 3 * time.Second, Types: types}

err := c.Connect("host:3456")                      // client
err := c.ListenOne(":3456", onConnect, onError)    // server, one client at a time
err := c.WriteMsg(msgType, data)
c.Disconnect()
err := c.Close()
```

- The module is `github.com/kanocz/sxchnge/v2`, the package is imported as `github.com/kanocz/sxchnge/v2/go`. It needs Go 1.23 or newer.
- `WriteMsg` can be called from several goroutines. A failed write closes the connection: part of the frame may be on the wire, so every later `WriteMsg` returns an error until the next connection.
- Callbacks run one at a time in the read loop. After `Connect` on a connected client the first callback of the new connection waits until a callback of the old one has returned. The slice they get is reused for the next message: copy it to keep it.
- `Disconnect()` closes the current connection. A blocked read returns at once and no callback runs after it. A `ListenOne` server goes on to accept the next client.
- `Close()` does the same and also stops a `ListenOne` server. The `Connection` can then be used for `Connect` or `ListenOne` again.
- `Connect` on a `Connection` that is already connected closes the previous connection first.
- `ListenOne` calls `onConnect` in a new goroutine for every client; the channel it gets is closed when that connection ends. Errors of the connection, a panic in a callback included (with its stack trace), go to `onError`. Both callbacks are required.

Full programs: [go/example](go/example).

## C

The functions and their return codes are described in [c/sxchnge.h](c/sxchnge.h); full programs are in [c/example](c/example).

```c
SXInit();
SXListen("127.0.0.1", 3456, &conn);   // NULL instead of the address: every IPv4 interface
int sock = SXAccpet(&conn);
SXProcessMsg(&conn, sock);            // reads one message, calls its callback
SXWriteMsg(&conn, sock, type, data, len);
SXClose(sock);
```

- One `struct SXConnection` serves every socket accepted from its listener.
- Per socket one thread may read while another one writes. Two writers on the same socket need a lock in the calling code.
- Close the sockets with `SXClose`, not `close`: it also frees the AES state of the socket.
- A socket connected with a key stays encrypted for its whole life. `AESKey` is read in the handshake; clearing it afterwards does not send anything in the clear.
- An encrypted socket needs a descriptor below 65536.
- `ReadTimeout` applies to each read of `SXProcessMsg` (the type byte, the size, the data with its CRC; with a key the length, then the rest of the record), so the first one is the wait for a new message. `WriteTimeout` covers one whole frame.
- `ConnectTimeout` covers the TCP connects to all the addresses of the host together; each address gets an equal share of the time that is left, so one that does not answer leaves time for the next. Resolving a host name is not included.
- A signal neither fails a call nor restarts its timeout, with one exception: `SXAccpet` waiting for a client returns `-1` with `errno` `EINTR`. A handler that sets a flag, installed without `SA_RESTART`, is the way to stop an accept loop. `ECONNABORTED` from `SXAccpet` is no reason to stop a server either.
- The sockets are non-blocking and have close-on-exec set. The library waits in `poll`; a program that calls `send` or `recv` on such a socket itself gets `EAGAIN` instead of waiting.

Build options:

| Command | Result |
| --- | --- |
| `make -C c` | no encryption, no OpenSSL; `SXConnect`, `SXListen` and `SXAccpet` return `-7` when `AESKey` is set, `SXUDPOpen` always |
| `make -C c ENCRYPTION=1` | AES support, needs the OpenSSL headers and `-lcrypto` at link time |

`make` does not notice a changed `ENCRYPTION`: add `-B` when switching. `struct SXConnection` is the same in both builds, so the define is needed only for `sxchnge.c`, not for the code that includes `sxchnge.h`.

All four example programs take the AES key as an optional argument, for example `server-example 00112233445566778899AABBCCDDEEFF`.

## Changes from protocol 1.1 that need attention in the calling code

Both versions:

- No connection between protocol 2.0 and 1.1, with or without a key.
- With a key, a peer with another key is refused in the handshake. Before, the connection was made and the first message failed.
- With a key, a message costs 21 bytes on top of its data (length, type, tag); it was 1 to 9.
- A type without data (`SizeBytes` 0) has to be defined on both sides. Before, the handshake passed and the first message of that type ended the connection.
- Writing a buffer with data to a type without data is an error. Before, the data was dropped and the call succeeded.
- The wire format is little-endian on every host; it was host byte order.

Go:

- The import path is `github.com/kanocz/sxchnge/v2/go`.
- A zero `ReadTimeout` or `WriteTimeout` means no limit. Before, every read or write failed at once.
- `WriteMsg` returns an error for a fixed-size type when the buffer is longer than `FixedSize`. Before, it sent the first `FixedSize` bytes.

C:

- `MaxSize` 0 lets only messages without data pass, as in Go. Before, it meant no limit.
- `SizeBytes` 4 is supported.
- `SXConnect` and `SXAccpet` return `-9` when the key confirmation fails: another key on the other side, or a handshake changed on the way.
- A zero `ReadTimeout` no longer lets a silent client hold `SXAccpet` forever: the handshake gets 10 s.
- `SXProcessMsg` returns `-3` with a key for a message that is not authentic and for a socket without cipher state, and `-4` also for a size the type does not allow.
- `SXWriteMsg` returns `-2` for data given to a type without data.

## Changes after v1.1.3 that need attention in the calling code

These are also in the last v1 code on `master`; they did not change the wire format of protocol 1.1.

Go:

- `Connection.CloseChan` is gone. Replace `close(c.CloseChan)` with `c.Disconnect()`, or with `c.Close()` to stop a `ListenOne` server too.
- `WriteMsg` returns an error for a message longer than `MaxSize`. Before, the message was sent and the peer dropped the connection.
- `WriteMsg` before `Connect` returns an error instead of a nil pointer panic.
- The handshake now compares `SizeBytes`. Two Go programs that define the same type with different `SizeBytes` no longer connect.
- A panic in a callback reaches `onError` together with its stack trace; before, `ListenOne` reported nothing. The library no longer prints the panic to stdout.
- `ListenOne` returns an error when `onConnect` or `onError` is nil. Before, the first failed handshake crashed the program.
- A failed `WriteMsg` closes the connection. Before, the next `WriteMsg` returned nil although its frame followed half of the previous one and was lost.
- `WriteMsg` during a handshake returns an error at once. Before, it waited for the handshake, up to `ReadTimeout` with a silent peer.
- The size limits are 65535 bytes for `SizeBytes` 2 and 16777215 for 3 (they were 65025 and 16581375).
- `KeepAlive` 0 turns keep-alive off. Before, the default of the Go runtime stayed on: probes after 15 s of silence.
- `Connect` and `ListenOne` return an error for an invalid `AESKey` before any network activity. Before, `ListenOne` started and reported the key through `onError` on every connection.
- The module needs Go 1.23 (it was 1.16), for `net.KeepAliveConfig`. Built with Go 1.23 or newer, the old code set only the idle time from `KeepAlive`, and the probe interval stayed at the 15 s of the Go runtime.
- Callbacks of a client never overlap. Before, `Connect` on a connected client could start a callback of the new connection while one of the old connection was still running. A callback that never returns now blocks the callbacks of the next connection.
- The package compiles for 32-bit platforms; `WriteMsg` did not.

C:

- Encryption is compiled in only with `-DSX_ENCRYPTION` (`make ENCRYPTION=1`). A program that sets `AESKey` and links a library built without it gets `-7` from `SXConnect`, `SXListen` and `SXAccpet`.
- `SXListen(port, conn)` became `SXListen(ip, port, conn)`. Pass `NULL` as `ip` for the old behaviour.
- `SXClose(sock)` is new. Replace `close()` on sockets from `SXConnect`, `SXAccpet` and `SXListen` with it.
- `struct SXConnection` has a new last field `ConnectTimeout`; zero keeps the system default. The struct grew, so recompile everything that includes the header.
- `SXConnect` resolves the host with `getaddrinfo` and accepts IPv6 addresses. It no longer returns `-1` and `-3`: a failed connection to every resolved address is `-4`.
- `SXListen` returns `-3` also for an address that does not resolve.
- `SXWriteMsg` returns `-3` for a message longer than `MaxSize` and `-10` when out of memory. It sends a frame with one `send` instead of three.
- `SXProcessMsg` returns `-1` for a type with `SizeBytes` outside `-1..3`.
- `KeepAlive` is now also the idle time before the first probe (it was the system default, 7200 s on Linux). Zero turns keep-alive off.
- Writing to a connection closed by the peer returns `-5`; before, the process got SIGPIPE.
- The size limits are 65535 bytes for `SizeBytes` 2 and 16777215 for 3 (both were 65025).
- `TCP_NODELAY` is set on every connection, as in the Go version.
- `SXListen`, `SXConnect` and `SXAccpet` return `-8` for an invalid `AESKey` before any I/O. Before, `SXListen` succeeded and every `SXAccpet` returned `-6`, the code of a failed handshake.
- The timeouts are deadlines kept by the library; `SO_RCVTIMEO` and `SO_SNDTIMEO` are no longer set. `ReadTimeout` covers a whole read and `WriteTimeout` a whole frame on every system: before, a peer that sent or took a few bytes at a time could stretch them, and so could signals. A signal in the middle of a message no longer fails `SXProcessMsg`.
- The sockets returned by `SXConnect` and `SXAccpet` are non-blocking, and all sockets of the library have close-on-exec set.
- `ConnectTimeout` covers all the addresses of a host together, each address with an equal share of the time that is left. It does not cover the name lookup. A value below 1 ms counts as 1 ms.
- A signal during the connect no longer fails `SXConnect`. `SXAccpet` still returns `-1` with `errno` `EINTR` when a signal arrives while it waits for a client.
- A failed `SXConnect` or `SXListen` sets `conn->socket` to `-1`. Before, the old value stayed there: the descriptor of an earlier connection, or 0 in a zeroed struct.
- `SXWriteMsg` takes `const void *msg`; the `(char *)` casts in the calling code are no longer needed.
- `SXInit` always returns 0.
- With `AESKey` set, a socket without cipher state (closed with `SXClose`, or not returned by `SXConnect` or `SXAccpet`) gets `-5` from `SXWriteMsg` and `-2` from `SXProcessMsg`. Before, the data passed unencrypted.

## UDP

The UDP mode sends one typed message per datagram. It costs 34 bytes on top of the data and needs no handshake: the first packet carries a message. Every packet is encrypted and authenticated with AES-256-GCM, so `AESKey` is required, with the same format as for TCP. A packet older than `Window` seconds is dropped.

The library does not retransmit, acknowledge, order or split messages. Packet layout, key derivation and the checks of the receiver are in [PROTOCOL.md](PROTOCOL.md#udp), together with the list of what the mode does not protect against.

Go and C talk to each other. In C the mode needs OpenSSL libcrypto: the socket variant works only in a `libsxchnge.a` built with `make -C c ENCRYPTION=1` (otherwise `SXUDPOpen` returns `-7`), and the generated functions include the OpenSSL headers.

### Rules for UDP programs

The library enforces only the byte order, and the padding in Go.

- **Type ids by direction.** A link uses ids 0 to 32767 for one direction and 32768 to 65535 for the other, and a node has handlers only for the half it receives. A type that a side only sends has no handler there: a nil callback in Go, a NULL `Callback` in the C socket variant, a `TX`, `TXA` or `TX0` kind in the generated variant. A packet of such a type that arrives anyway is checked for its size and then dropped with the no-handler error (`ErrUDPNoHandler`, `-7`). A packet that somebody sends back to its sender ends there.
- **No padding.** A struct sent as a message has no padding between its fields or at its end. Order the fields from the largest to the smallest and fill the end with an explicit field. `struct { uint64_t a; uint16_t b; }` is 16 bytes in memory, 6 of them padding, and is not accepted as it is: add `uint8_t pad[6]`, or use fields of 2 bytes and less for a 10-byte message. The same definition then has the same layout in C and Go, and every field is aligned.
- **Little-endian hosts only.** `sxudp.h` stops the build with `#error` on a big-endian host; `Handle` and `HandleSlice` return an error there.
- **Clocks.** The clocks of both sides differ by less than the window. A clock that is further off loses every packet with the time error (`ErrUDPTime`, `-3`).
- **Repeats.** Inside the window a packet can arrive any number of times and in any order. Messages tolerate that, or carry their own version number.

`Size` · `Max` + 34 is at most 65507 bytes, the largest UDP payload over IPv4. On a link with an MTU of 1500 bytes a message fits in one IP packet with up to 1438 bytes of data over IPv4 and 1418 over IPv6; a larger datagram goes out in IP fragments.

### UDP in Go

```go
u := &sxchange.UDP{AESKey: key, Window: 3 * time.Second, OnError: onError}

ack, err := sxchange.Handle[cfgAck](u, 32769, nil)  // a type this side only sends
_, err = sxchange.Handle(u, 1, func(m *cfgSet, from netip.AddrPort, u *sxchange.UDP) { ... })
_, err = sxchange.HandleSlice(u, 2, 100, func(s []sample, from netip.AddrPort, u *sxchange.UDP) { ... })

err = u.SetHost("ctl", "10.0.0.2:3458")
err = u.Listen(":3457")                // binds, starts the read loop and returns
err = ack.Send("ctl", &cfgAck{ID: 1})  // or ack.SendTo(from, ...)
err = u.Close()
```

- `Window` is whole seconds, from 1 to 2^31-1. `Listen` returns an error for any other value, for an empty or invalid `AESKey` and for an invalid table.
- `Handle[T]` adds a type with `Size` the size of `T`, `Max` 1 and `Fixed` true; `HandleSlice[T]` one with `Size` the size of `T`, `Max` `max` and `Fixed` false, `max` from 1 to 65507. Call them before `Listen`. `T` may hold only `int8` to `int64`, `uint8` to `uint64`, `float32`, `float64`, and arrays and structs of these, without padding; anything else, a `T` of size 0, an id registered twice and a call after `Listen` return an error. A nil callback defines a type that is only sent.
- The returned `*UDPMsg[T]` and `*UDPSlice[T]` send with `Send(host, v)` and `SendTo(addr, v)`. A `HandleSlice` callback gets an empty slice for a message with zero elements.
- Without the typed functions, fill `Types` (`map[uint16]UDPType` with `Size`, `Max`, `Fixed` and a `Callback` of type `UDPCB`) and call `u.Send(host, msgType, data)` or `u.SendTo(addr, msgType, data)`. `Listen` copies `Types`: later changes to the map have no effect.
- One socket sends and receives. A program that only sends listens on port 0; `LocalAddr()` returns the bound address.
- `SetHost(id, addr)` resolves `addr` at once and adds or replaces the host; `RemoveHost(id)` forgets it. Both work at any time, also while `Send` runs. A packet from an address that is not a host is delivered like any other: the key decides.
- `Send` and `SendTo` can be called from several goroutines. They return an error before `Listen`, for an unknown host, for a type that is not in the table, and `ErrUDPSize` for data that does not fit the type.
- Callbacks run one at a time in the read loop. `data`, `*m` and the slice point into the receive buffer and are valid until the callback returns; copy whatever is needed later. A callback may answer with `Send` or `SendTo`. Do not call `Close` from a callback or from `OnError`: `Close` waits for the read loop, and both run in it.
- `OnError(err, from)` is optional. It gets every dropped packet with one of the error variables below, socket errors with a zero `from`, and a panic in a callback with its stack trace; the read loop then goes on with the next datagram. Without `OnError` a panic in a callback is recovered and discarded, stack trace included.

| Error | Dropped because |
| --- | --- |
| `ErrUDPShort` | shorter than 34 bytes |
| `ErrUDPTable` | table tag of another table |
| `ErrUDPTime` | time outside `Window` |
| `ErrUDPAuth` | the GCM tag does not verify |
| `ErrUDPType` | the type id is not in the table |
| `ErrUDPSize` | the length does not fit the type, or the datagram is longer than the largest packet of the table |
| `ErrUDPNoHandler` | the type has no callback on this side |

`Send`, `SendTo` and the receive path allocate nothing per packet; `go/udp_alloc_test.go` checks it.

Full program: [go/example/udp](go/example/udp), run as `udp-example node <key>` and `udp-example ctl <key>`.

### UDP in C: generated functions

`c/sxudp.h` and `c/sxudp_gen.h` work without sockets and without `libsxchnge.a`. The program receives and sends the datagrams itself and links with `-lcrypto`. `sx_udp_seal`, `sx_udp_open` and the generated functions make no allocation of their own, no system call and read no clock; only `sx_udp_init` allocates. What OpenSSL allocates inside them is in [OpenSSL allocations and the error queue](#openssl-allocations-and-the-error-queue).

The program lists its types once, declares the handlers of the received types and includes the generator:

```c
struct cfg_set { uint64_t id; double value; };
struct sample { uint32_t seq; uint16_t port; uint16_t flags; };
struct cfg_ack { uint64_t id; };

static void sx_on_cfg_set(const struct cfg_set *m, void *ctx);
static void sx_on_samples(const struct sample *m, size_t count, void *ctx);

#define SX_UDP_TYPES(RX, TX, RXA, TXA, RX0, TX0) \
  RX(1, cfg_set, struct cfg_set)                 \
  RXA(2, samples, struct sample, 100)            \
  TX(32769, cfg_ack, struct cfg_ack)
#include "sxudp_gen.h"

struct sx_udp u;
int rc = sx_udp_init(&u, hexkey, 3, sx_udp_types, SX_UDP_NTYPES); // window 3 s

_Alignas(8) uint8_t buf[SX_UDP_LARGEST_PACKET + 1];
ssize_t len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
uint32_t now = (uint32_t)time(NULL);
rc = sx_udp_parse(&u, now, buf, (size_t)len, &ctx); // calls sx_on_cfg_set or sx_on_samples

_Alignas(8) uint8_t out[SX_UDP_OVERHEAD + sizeof(struct cfg_ack)];
int n = sx_udp_pack_cfg_ack(&u, now, &ack, out);   // packet length or a negative code
sx_udp_free(&u);
```

| Kind | Message | Handler the program writes | Function the header makes |
| --- | --- | --- | --- |
| `RX(id, name, T)` | one `T` | `void sx_on_<name>(const T *m, void *ctx)` | |
| `RXA(id, name, T, max)` | 0 to `max` of `T` | `void sx_on_<name>(const T *m, size_t count, void *ctx)` | |
| `RX0(id, name)` | no data | `void sx_on_<name>(void *ctx)` | |
| `TX(id, name, T)` | one `T` | | `int sx_udp_pack_<name>(struct sx_udp *u, uint32_t now, const T *m, uint8_t *out)` |
| `TXA(id, name, T, max)` | 0 to `max` of `T` | | `int sx_udp_pack_<name>(struct sx_udp *u, uint32_t now, const T *m, size_t count, uint8_t *out)` |
| `TX0(id, name)` | no data | | `int sx_udp_pack_<name>(struct sx_udp *u, uint32_t now, uint8_t *out)` |

- A name may be used once among the received kinds and once among the sent kinds, so `RX(1, x, T)` and `TX(2, x, T)` can both use `x`; the handler is `sx_on_x` and the function `sx_udp_pack_x`.
- The header also makes the table `sx_udp_types` with `SX_UDP_NTYPES` entries for `sx_udp_init`, and `sx_udp_parse`. One list per translation unit.
- `sx_udp_init(u, hexkey, window, types, ntypes)` takes the key as 32, 48 or 64 hex digits and the window in seconds, from 1 to 2^31-1. It returns 0 or a negative code. `sx_udp_free` is safe after a failed init.
- `now` is the unix time in seconds; the caller reads the clock, for a received datagram after it has arrived.
- `sx_udp_parse` decrypts in place and calls the handler with a pointer into the buffer, valid until the buffer is reused. `ctx` goes to the handler untouched; put the address of the sender there if the handler needs it.
- The buffer given to `sx_udp_parse` is aligned to 8 bytes (an `assert` checks it). The data starts at offset 16, so every field of the structs is aligned. The `out` buffer of a pack function can be unaligned when the message is copied from elsewhere. A message built in place through a `T *` at `out + 16` needs `out` aligned to 8 bytes; the pack function then does not copy it.
- `SX_UDP_LARGEST_PACKET` is the largest packet of the list: 34 bytes plus the largest message. `sx_udp_parse` returns `-6` for a longer datagram before step 1, without the AES-GCM pass. The receive buffer has one byte more: a longer datagram arrives cut to the buffer, fills it and gets `-6` the same way instead of being decrypted.
- A `struct sx_udp` is used by one thread at a time. A program with several threads calls `sx_udp_init` once per thread, and each call draws its own random counter. Do not copy an initialized `struct sx_udp` and do not send from both processes after a `fork()`: the copies send the same counter values, so two packets can get the same time and counter under one key. That repeated GCM nonce lets somebody who sees both packets forge messages for every user of the key.
- The generator stops the build when a struct is aligned to more than 8 bytes or a message does not fit in 65507 bytes. It cannot see padding: the examples put their structs between `#pragma GCC diagnostic push`, `#pragma GCC diagnostic warning "-Wpadded"` and `#pragma GCC diagnostic pop`, and gcc and clang then warn about every padding byte.
- Compile with `-fno-strict-aliasing` (gcc and clang), as [c/example/udp/Makefile](c/example/udp/Makefile) does. The handlers get a `const T *` into a byte buffer, and ISO C aliasing rules do not cover reading a declared byte buffer through a struct pointer.
- A program that keeps its own table calls the core directly: `sx_udp_seal` writes a packet, `sx_udp_open` does steps 1 to 4 of the receiver, returns `-6` for a datagram above 65507 bytes after step 3, and leaves the type table to the caller.

Codes of `sx_udp_init`, `sx_udp_parse` and the pack functions, from `sxudp.h`:

| Code | Name | Meaning |
| --- | --- | --- |
| -1 | `SX_UDP_ESHORT` | shorter than 34 bytes |
| -2 | `SX_UDP_ETABLE` | table tag of another table |
| -3 | `SX_UDP_ETIME` | time outside the window |
| -4 | `SX_UDP_EAUTH` | the GCM tag does not verify |
| -5 | `SX_UDP_ETYPE` | type id not in the table |
| -6 | `SX_UDP_ESIZE` | length does not fit the type; from a pack function, `count` above `max` |
| -7 | `SX_UDP_ENOHANDLER` | a type this side only sends |
| -8 | `SX_UDP_EKEY` | key not 32, 48 or 64 hex digits |
| -9 | `SX_UDP_ECONFIG` | window outside 1 to 2^31-1, an invalid entry or two entries with one id |
| -10 | `SX_UDP_ECRYPTO` | OpenSSL failed, out of memory included |

Full program: [c/example/udp/udp-node.c](c/example/udp/udp-node.c).

### UDP in C: socket variant

`SXUDPOpen`, `SXUDPWriteMsg`, `SXUDPProcessMsg` and `SXUDPClose` in `sxchnge.h` add a socket and a table with callbacks to the core. This variant reads the clock with `time()` itself: in `SXUDPWriteMsg` before the packet is built, in `SXUDPProcessMsg` after the datagram has arrived.

```c
static const struct SXUDPType types[] = {
    {1, sizeof(struct cfg_set), 1, 1, NULL},   // only sent
    {2, sizeof(struct sample), 100, 0, NULL},  // only sent
    {32769, sizeof(struct cfg_ack), 1, 1, cfgAckHandler},
};
struct SXUDP u = {.Types = types, .NTypes = 3, .AESKey = key, .Window = 3,
                  .ReadTimeout = {.tv_sec = 1}};

SXUDPOpen("127.0.0.1", 3458, "127.0.0.1", 3457, &u); // local address, then the peer
SXUDPWriteMsg(&u, 1, &cfg, sizeof(cfg));
SXUDPProcessMsg(&u);                                 // waits for one datagram, calls its callback
SXUDPClose(&u);
```

- One peer per `struct SXUDP`. The socket is connected to the first address of `host`, so the kernel drops datagrams from other addresses. `localIP` `NULL` binds any address of the family of `host`, `localPort` 0 any port.
- The callback `void cb(void *data, size_t size, struct SXUDP *u)` gets `data` aligned to 8 bytes in the receive buffer, valid until the next `SXUDPProcessMsg`; `NULL` when `size` is 0. Programs cast `data` to their struct, so the `-fno-strict-aliasing` note above applies here too.
- One writer and one reader per `struct SXUDP`: one thread may call `SXUDPWriteMsg` while another calls `SXUDPProcessMsg`. The send buffer and the receive buffer are allocated once in `SXUDPOpen`, so two writers or two readers need a lock in the calling code. A callback that answers with `SXUDPWriteMsg` counts as the writer. Two writers without a lock can send the same counter value twice.
- `Types` stays valid and unchanged until `SXUDPClose`.
- Call `SXUDPOpen` once per sender. A copy of an open `struct SXUDP` shares the counter of the original, so the copy and the original used from two threads are two writers without a lock. The two processes after a `fork()` each hold the same counter value and send the same values. Either way two packets can get the same time and counter under one key, which breaks GCM for every user of that key.
- A negative result of `SXUDPWriteMsg` or `SXUDPProcessMsg` leaves the socket usable, unlike the TCP functions.
- On Linux, after a datagram to a port that nobody has open, the next call fails once with `errno` `ECONNREFUSED`: `SXUDPProcessMsg` returns `-12`, `SXUDPWriteMsg` `-5`, and the message of that `SXUDPWriteMsg` call was not sent. The kernel reports the ICMP "port unreachable" on the connected socket. The call after that works; keep calling.
- The socket is non-blocking and has close-on-exec set; the library waits in `poll`.

| Function | Codes |
| --- | --- |
| `SXUDPOpen` | `0`; `-1` socket or socket options, `-2` host not resolved, `-3` `localIP` not resolved or bind failed, `-4` connect failed, `-7` library built without `ENCRYPTION=1` or for a big-endian host, `-8` invalid `AESKey`, `-9` `Window` 0 or above 2^31-1 or an invalid table, `-10` out of memory or OpenSSL failure |
| `SXUDPWriteMsg` | `0`; `-1` type not in `Types`, `-2` `msgLen` does not fit the type, `-5` send failed (`errno` tells why) or `u` not open, `-10` OpenSSL failure |
| `SXUDPProcessMsg` | `0` after the callback ran; `-1` to `-7` as in the table of `sxudp.h` above (`-6` also for a datagram longer than the largest packet of `Types`, dropped before decryption), `-11` nothing arrived within `ReadTimeout`, `-12` socket error (`errno` tells why) or `u` not open |
| `SXUDPClose` | the result of `close()`: `0`, or `-1` with `errno`; `0` when no socket is open |

A zero `ReadTimeout` waits without a limit. `SXUDPClose` is safe after a failed `SXUDPOpen` and sets `socket` to `-1`.

Full programs: [c/example/udp](c/example/udp). Build the library with `make -C c ENCRYPTION=1`, then `make -C c/example/udp`; `udp-ctl <key>` sends to `udp-node <key>` on 127.0.0.1.

### OpenSSL allocations and the error queue

Per packet the library makes only EVP calls on contexts created at setup. Whether OpenSSL allocates in those calls depends on its version:

| OpenSSL | Valid packet | Rejected packet |
| --- | --- | --- |
| 3.0.22 (Debian 12) | 0 allocations | 0 allocations, nothing in the error queue |
| 4.1 (macOS) | 0 allocations | 2 allocations, the error "bad decrypt" in the error queue of the thread |

The library does not clear the error queue. A program that reads the OpenSSL error queue itself clears it, for example with `ERR_clear_error()` before its own OpenSSL calls.

`make -C c evp-alloc-check` builds and runs `c/evp-alloc-check`, which measures both counts for the installed OpenSSL: 2,000,000 rounds of seal and open of 66 bytes, every fourth with a changed tag. It prints the OpenSSL version, the allocations for valid and for rejected packets and the time per round. The exit status is 0 when both counts are 0, 1 when valid packets allocate or the check itself fails, and 2 when only rejected packets allocate; `make` then reports `Error 2`, which is the result with OpenSSL 4.1. Run it after every OpenSSL upgrade on the production hosts.

## Tests

```sh
go test -race ./go/              # Go library
go test ./go/                    # also the allocation tests of the UDP mode, which do not run under -race
GOOS=linux GOARCH=386 go vet ./go/   # the Go library compiles for a 32-bit platform
make -B -C c test                # C library without encryption
make -B -C c ENCRYPTION=1 test   # C library with encryption, UDP mode included (test-udp.c, test-udp-gen.c)
make -B -C c SAN=address,undefined test   # the same tests under sanitizers; SAN=thread for TSan; add ENCRYPTION=1 for UDP
./interop-test.sh                # C and Go examples against each other: TCP plain and encrypted, UDP; needs ports 3456 to 3458
```

`make -B -C c ENCRYPTION=1 test` fails when OpenSSL allocates for a valid UDP packet, and with OpenSSL before 4 also for a rejected one. With OpenSSL 4 and later it prints the allocations for 25000 rejected packets instead.
