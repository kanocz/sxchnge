//go:build !race

package sxchange

import (
	"net/netip"
	"testing"
	"time"
	"unsafe"
)

// Under the race detector sync.Pool drops items on purpose, so these run without it.

func TestUDPSendAllocs(t *testing.T) {
	a := udpEndpoint(t, vectorTypes(), nil)
	b := udpEndpoint(t, vectorTypes(), nil)
	addr, data := udpAddr(b), []byte{1, 2, 3}
	failed := 0
	n := testing.AllocsPerRun(1000, func() {
		if a.SendTo(addr, 3, data) != nil {
			failed++
		}
	})
	if n != 0 || failed != 0 {
		t.Fatalf("%v allocations, %d failed sends", n, failed)
	}
}

func TestUDPReceiveAllocs(t *testing.T) {
	types := vectorTypes()
	calls := 0
	t3 := types[3]
	t3.Callback = func([]byte, netip.AddrPort, *UDP) { calls++ }
	types[3] = t3
	errors := 0
	u := &UDP{AESKey: key128, Window: 3 * time.Second, Types: types,
		OnError: func(error, netip.AddrPort) { errors++ }}
	if err := u.Listen("127.0.0.1:0"); err != nil {
		t.Fatal(err)
	}
	defer u.Close()
	good := append([]byte{}, vectorCore(t, 3*time.Second).seal(make([]byte, 100), udpNow(), 3, []byte{1, 2, 3})...)
	bad := append([]byte{}, good...)
	bad[20] ^= 1
	buf, from := make([]byte, 100), netip.MustParseAddrPort("127.0.0.1:9")
	if n := testing.AllocsPerRun(1000, func() { u.receive(buf[:copy(buf, good)], from) }); n != 0 {
		t.Fatalf("good packet: %v allocations", n)
	}
	if n := testing.AllocsPerRun(1000, func() { u.receive(buf[:copy(buf, bad)], from) }); n != 0 {
		t.Fatalf("bad packet: %v allocations", n)
	}
	if calls != 1001 || errors != 1001 {
		t.Fatalf("%d callbacks, %d errors", calls, errors)
	}
}

func TestUDPTypedAllocs(t *testing.T) {
	calls := 0
	u := &UDP{AESKey: key128, Window: 3 * time.Second}
	msg, err := Handle(u, 1, func(m *tCfgSet, _ netip.AddrPort, _ *UDP) { calls += int(m.ID) })
	if err != nil {
		t.Fatal(err)
	}
	if err := u.Listen("127.0.0.1:0"); err != nil {
		t.Fatal(err)
	}
	defer u.Close()
	v := tCfgSet{ID: 1, Value: 2}
	sink := &UDP{AESKey: key128, Window: 3 * time.Second}
	if _, err := Handle[tCfgSet](sink, 1, nil); err != nil {
		t.Fatal(err)
	}
	if err := sink.Listen("127.0.0.1:0"); err != nil {
		t.Fatal(err)
	}
	defer sink.Close()
	addr := udpAddr(sink)
	failed := 0
	if n := testing.AllocsPerRun(1000, func() {
		if msg.SendTo(addr, &v) != nil {
			failed++
		}
	}); n != 0 || failed != 0 {
		t.Fatalf("send: %v allocations, %d failed", n, failed)
	}
	pkt := make([]byte, 100)
	pkt = append([]byte{}, u.run.Load().core.seal(pkt, udpNow(), 1, (*[16]byte)(unsafe.Pointer(&v))[:])...)
	buf, from := make([]uint64, 13), netip.MustParseAddrPort("127.0.0.1:9")
	b := unsafe.Slice((*byte)(unsafe.Pointer(&buf[0])), 100)
	if n := testing.AllocsPerRun(1000, func() { u.receive(b[:copy(b, pkt)], from) }); n != 0 {
		t.Fatalf("receive: %v allocations", n)
	}
	if calls != 1001 {
		t.Fatalf("%d callbacks", calls)
	}
}
