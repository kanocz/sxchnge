# sxchnge protocol 2.0

Two transports: one TCP connection between a client (`Connect`, `SXConnect`) and a server (`ListenOne`, `SXAccpet`), described from "Hello" to "Without a key", and single UDP datagrams, described in "UDP". Both take the same `AESKey`; their wire formats have nothing in common. Every integer is little-endian. A peer that speaks protocol 1.1 does not get through the TCP handshake: it sees another version in the hello and closes the connection.

## Hello

Each side sends its hello as soon as the connection is open and then reads the hello of the peer. 1324 bytes:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 8 | `s x c h n g 2 0`; byte 4 is `E` instead of `n` when a key is set |
| 8 | 32 | nonce: random bytes with a key, zero without |
| 40 | 4 | `MaxSize` |
| 44 | 256 | `SizeBytes` of every type as a signed byte; -128 for a type that is not defined |
| 300 | 1024 | `FixedSize` of every type, 4 bytes each; 0 for a type that is not defined |

Everything except the nonce has to be equal on both sides, or the connection is closed.

## With a key

The shared key is 16, 24 or 32 bytes. It has to be random (`openssl rand -hex 32`): somebody who records a handshake can test guesses against it offline, which is hopeless for 128 random bits and easy for a password.

### Keys

```
key client→server = HMAC-SHA256(shared key, "sxchnge2 client" || client hello || server hello)
key server→client = HMAC-SHA256(shared key, "sxchnge2 server" || client hello || server hello)
```

Both are AES-256-GCM keys. Each direction counts its records from 0. The 12-byte GCM nonce of a record is its number in 8 bytes followed by 4 zero bytes.

### Key confirmation

After the hello each side sends record 0 of its direction, with no data and no additional data: the 16-byte tag alone. Then it reads the tag of the peer and verifies it. A failure means that the peer has another key, or that a hello was changed on the way: the keys depend on both hello packets.

### Messages

Records 1, 2, ... of a direction, one per message:

| Size | Field |
| --- | --- |
| 4 | n = length of the data + 1, in the clear |
| n | the data followed by the type byte, encrypted |
| 16 | tag |

The 4 length bytes are the additional data of the record. The receiver refuses n = 0 and n - 1 > `MaxSize` before it reads the rest. After the tag is verified it refuses a type that is not defined and a length the type does not allow: not `FixedSize` for `SizeBytes` -1, not 0 for `SizeBytes` 0, 2^(8·`SizeBytes`) or more for `SizeBytes` 1 to 3. The data of one message is at most 2^32 - 2 bytes.

The type byte comes last so that the data starts at the beginning of the buffer and keeps its alignment.

### What this gives

Somebody in the path without the key cannot pass the handshake, read a message, change one, add one, repeat one, reorder or drop one without the receiver closing the connection, and cannot replay a recorded session: the nonce of the other side gives new keys. A record is only good for its direction.

Not covered:

- The length of every message and the hello with the type table are visible.
- Sessions recorded today can be read by somebody who gets the key later (no forward secrecy).
- A peer that has the key is trusted completely.
- The two sides have no names. The handshake proves that the peer has the key, not which holder of the key it is: somebody in the path can connect a client to another server with the same key and the same hello fields, also to a server in the process of the client itself. Use one key for one link.
- Somebody in the path can still close the connection or hold data back until `ReadTimeout`. Closing it early cuts off the last messages, and the receiver sees the same as when the sender closes.

## Without a key

No confirmation. One message:

| Size | Field |
| --- | --- |
| 1 | type |
| `SizeBytes` (0 to 4) | length of the data; absent for `SizeBytes` -1 and 0 |
| length | data |
| 4 | CRC-32 of the data, Koopman polynomial (`crc32.Koopman` in Go); absent when there is no data |

This protects against line noise only. Anybody who can reach the port can pass the handshake by sending the hello back.

## UDP

One datagram is one message, with 34 bytes on top of the data. There is no connection and no handshake: the first datagram already carries a message. A key is required; every packet is encrypted and authenticated with AES-256-GCM.

| Offset | Size | Field | |
| --- | --- | --- | --- |
| 0 | 4 | table tag: the first 4 bytes of the table hash | clear |
| 4 | 4 | time of sending, unix seconds modulo 2^32 | clear |
| 8 | 8 | packet counter of the sender | clear |
| 16 | n | data | encrypted |
| 16 + n | 2 | type id | encrypted |
| 18 + n | 16 | GCM tag | clear |

n is the length of the datagram minus 34. The shortest packet is 34 bytes, the longest 65507, the largest UDP payload over IPv4.

The 12-byte GCM nonce is bytes 4 to 15: the time, then the counter. There is no additional data. The table tag needs no authentication: the key depends on the whole table hash, so a changed tag only gets the packet dropped. The type id comes after the data so that the data starts at offset 16 and keeps the alignment of the buffer.

### Type table

Both sides have a table of types. A type has an id from 0 to 65535 and three numbers:

| Field | Meaning |
| --- | --- |
| `Size` | bytes of one element |
| `Max` | most elements in one message |
| `Fixed` | the message has exactly `Max` elements |

With `Fixed` the data is exactly `Size` · `Max` bytes. Without `Fixed`, `Size` is at least 1, n is a multiple of `Size` and n / `Size` is at most `Max`; zero elements are a valid message. Setup refuses `Size` 0 without `Fixed`, two entries with one id, and an entry with `Size` · `Max` + 34 above 65507, the product computed in 64 bits.

| Message | `Size` | `Max` | `Fixed` |
| --- | --- | --- | --- |
| one struct of 24 bytes | 24 | 1 | yes |
| 0 to 100 structs of 16 bytes | 16 | 100 | no |
| 0 to 1200 bytes | 1 | 1200 | no |
| no data | 0 | 0 | yes |

### Table hash and key

```
table hash = SHA-256("sxchnge udp 1" || entries in ascending id order)
entry      = id (2 bytes) || Size (4 bytes) || Max (4 bytes) || Fixed (1 byte, 0 or 1)
key        = HMAC-SHA256(shared key, table hash)
```

The label is 13 ASCII bytes, without a terminating zero. The shared key is the decoded `AESKey`, 16, 24 or 32 bytes, as for TCP. The result is one AES-256-GCM key for both directions and for every host with the same shared key and table.

Whether a side has a handler for a type is not part of the entry, so both ends of a link compute the same hash. The window is not part of it either. Two programs with different tables get different tags and different keys.

### Counter and time

A sender is one counter state: one call of `sx_udp_init` or `SXUDPOpen` in C, one `Listen` of a `UDP` value in Go. That call draws a random 64-bit start from the system generator. Each packet takes the current value, which then grows by one modulo 2^64. The counter is never reset. A restart of the program, a new `Listen` after `Close` and a new `sx_udp_init` each make a new sender with a new random start. In Go all goroutines and targets of one `Listen` share one atomic counter.

The Go endpoint and the C socket variant read the time from the clock. The C core and the generated functions take it from the caller.

The nonce of one sender does not repeat, because its counter does not repeat within 2^64 packets. That holds only while each counter state sends from one place. A copy of an initialized `struct sx_udp` carries the same counter value, the two processes after a `fork()` carry the same counter state, and two threads that send through one `struct sx_udp` or `struct SXUDP` without a lock can read the same value. Each case can send two packets with the same time and counter under one key. A repeated GCM nonce shows the XOR of the two plaintexts and lets somebody who sees both packets forge messages for every user of that key.

Two senders with the same key share a nonce only if they use the same counter value in the same second. Their counters start at independent random values, so for two senders that probability is at most the number of packets both send in their lifetime divided by 2^64: about 1.7·10⁻⁷ when the two together send 100,000 packets per second for a year (3.2·10¹² packets). For k senders with one key the bound is the sum over all pairs: (k - 1) times the packets of all senders, divided by 2^64.

### Receiver

The receiver checks a datagram in this order. Each step drops it with its own code:

| Step | Dropped when | Go | C |
| --- | --- | --- | --- |
| 1 | shorter than 34 bytes | `ErrUDPShort` | -1 |
| 2 | the table tag differs from the own one | `ErrUDPTable` | -2 |
| 3 | the time is outside the window | `ErrUDPTime` | -3 |
| 4 | the GCM tag does not verify; decryption is in place | `ErrUDPAuth` | -4 |
| 5 | the type id is not in the table | `ErrUDPType` | -5 |
| 6 | the length does not fit the type | `ErrUDPSize` | -6 |
| 7 | the type has no handler on this side | `ErrUDPNoHandler` | -7 |

Steps 1 to 3 compare integers. Only a packet that passes them costs an AES-GCM pass.

Step 3 drops a packet when `(uint32)(now - time + window) > 2 * window`, all arithmetic modulo 2^32. A packet from the future passes up to the same distance, so a sender whose clock is ahead passes too. With `now` 5 and window 10, time 0xFFFFFFFE (7 s before, across the wrap) passes and time 0xFFFFFFF0 fails. The window is in whole seconds, from 1 to 2^31-1, and each side sets its own. Setup refuses 0, so a zero value does not turn the check off.

Step 7 is not an error of the peer. Under the rule that splits the type ids by direction (README, "Rules for UDP programs"), it is what a packet sent back to its sender looks like.

The Go endpoint and the C socket variant receive into a buffer one byte longer than the largest packet of the table. A datagram that fills it is dropped with the code of step 6 before step 1, without decryption. The generated C variant drops a datagram longer than the largest packet of its list the same way, in `sx_udp_parse`.

### Test vector

`go/udp_test.go` checks the table hash and both packets, `c/test-udp.c` both packets. No test compares the key line directly; a different key changes the bytes of a packet from offset 16 on.

```
shared key  00112233445566778899AABBCCDDEEFF
table       id 1:     Size 16, Max 1,    Fixed
            id 2:     Size 8,  Max 100
            id 3:     Size 1,  Max 1200
            id 32768: Size 0,  Max 0,    Fixed
table hash  72d0cda4687ea4e5106f9fb68d770af1ec8b3bf5ec4c7e76a8135d330db52fc0
key         f0e31f1adaf9e2937078351d64412827caea4c78e7456450ee7cf9214b32f76f

vector 1: time 1800000000, counter 0x0102030405060708, type 1, data 00 01 .. 0f
72d0cda400d2496b08070605040302015cc4e0f5836ac64ac07b518abfcd2632e72d72d4f1bca368ac109de7308df6b620ec

vector 2: time 1800000000, counter 0x0102030405060709, type 32768, no data
72d0cda400d2496b09070605040302014e8ec9ae8815404166137eca8995a37cb358
```

### Not covered

- Inside the window a packet can be delivered any number of times and in any order.
- A packet can be sent back to its sender. Only the direction rule for type ids stops it.
- A packet for one host is accepted by any other host with the same key and table. The address of the sender is not authenticated: somebody in the path can resend the packet of one host from the address of another. A program that depends on the sender puts a host id into the data, or uses a key and a port per host.
- The time of sending, the length and the table tag are visible. The type id is not.
- No forward secrecy. A peer with the key is trusted completely.
- A lost packet is lost: no retransmission, acknowledgement or ordering, and a message never spans two datagrams.
- A clock that is off by more than the window drops every packet, with the code of step 3.
- Every packet with the right table tag and a current time costs one AES-GCM pass, a forged one too. The tag and the time are visible in the network.
- With OpenSSL 4.1 a rejected packet costs two allocations inside OpenSSL. OpenSSL 3.0.22 makes none.
- Two senders with one key can repeat a nonce, with the probability given above. A repeated nonce lets somebody who sees both packets forge messages for that key.
