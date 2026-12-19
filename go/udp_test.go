package sxchange

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"net"
	"net/netip"
	"runtime"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"
)

func vectorTypes() map[uint16]UDPType {
	return map[uint16]UDPType{
		1:     {Size: 16, Max: 1, Fixed: true},
		2:     {Size: 8, Max: 100},
		3:     {Size: 1, Max: 1200},
		32768: {Fixed: true},
	}
}

const (
	vectorHash = "72d0cda4687ea4e5106f9fb68d770af1ec8b3bf5ec4c7e76a8135d330db52fc0"
	vector1    = "72d0cda400d2496b08070605040302015cc4e0f5836ac64ac07b518abfcd2632e72d72d4f1bca368ac109de7308df6b620ec"
	vector2    = "72d0cda400d2496b09070605040302014e8ec9ae8815404166137eca8995a37cb358"
	vectorTime = 1800000000
)

func vectorData() []byte {
	d := make([]byte, 16)
	for i := range d {
		d[i] = byte(i)
	}
	return d
}

func vectorCore(t *testing.T, window time.Duration) *udpCore {
	t.Helper()
	c, err := newUDPCore(key128, window, vectorTypes())
	if err != nil {
		t.Fatal(err)
	}
	return c
}

func mustHex(t *testing.T, s string) []byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func TestUDPVector(t *testing.T) {
	c := vectorCore(t, 3*time.Second)
	if h := udpTableHash(vectorTypes()); hex.EncodeToString(h[:]) != vectorHash {
		t.Fatalf("table hash %x", h)
	}
	c.counter.Store(0x0102030405060708)
	buf := make([]byte, 100)
	if got := c.seal(buf, vectorTime, 1, vectorData()); !bytes.Equal(got, mustHex(t, vector1)) {
		t.Fatalf("vector 1: %x", got)
	}
	if got := c.seal(buf, vectorTime, 32768, nil); !bytes.Equal(got, mustHex(t, vector2)) {
		t.Fatalf("vector 2: %x", got)
	}
	msgType, data, err := c.open(mustHex(t, vector1), vectorTime)
	if err != nil || msgType != 1 || !bytes.Equal(data, vectorData()) {
		t.Fatalf("open: %d %x %v", msgType, data, err)
	}
}

func TestUDPOpenDrops(t *testing.T) {
	c := vectorCore(t, 3*time.Second)
	good := mustHex(t, vector1)
	try := func(pkt []byte, now uint32) error {
		_, _, err := c.open(append([]byte(nil), pkt...), now)
		return err
	}
	if err := try(good[:33], vectorTime); err != ErrUDPShort {
		t.Fatal("short:", err)
	}
	bad := append([]byte(nil), good...)
	bad[0] ^= 1
	if err := try(bad, vectorTime); err != ErrUDPTable {
		t.Fatal("table:", err)
	}
	for _, now := range []uint32{vectorTime + 4, vectorTime - 4} {
		if err := try(good, now); err != ErrUDPTime {
			t.Fatal("time", now, err)
		}
	}
	for _, now := range []uint32{vectorTime + 3, vectorTime - 3} {
		if err := try(good, now); err != nil {
			t.Fatal("time", now, err)
		}
	}
	for i := 4; i < len(good); i++ {
		bad := append([]byte(nil), good...)
		bad[i] ^= 1
		want := ErrUDPAuth
		if i >= 5 && i < 8 { // the high bytes of the time leave the window
			want = ErrUDPTime
		}
		if err := try(bad, vectorTime); err != want {
			t.Fatalf("byte %d: %v, want %v", i, err, want)
		}
	}
}

func TestUDPTimeWrap(t *testing.T) {
	c := vectorCore(t, 10*time.Second)
	buf := make([]byte, 34)
	_, _, err := c.open(c.seal(buf, 0xFFFFFFFE, 32768, nil), 5)
	if err != nil {
		t.Fatal(err)
	}
	_, _, err = c.open(c.seal(buf, 0xFFFFFFF0, 32768, nil), 5)
	if err != ErrUDPTime {
		t.Fatal(err)
	}
}

func TestUDPTypeRules(t *testing.T) {
	cases := []struct {
		t   UDPType
		ok  []int
		bad []int
	}{
		{UDPType{24, 1, true, nil}, []int{24}, []int{0, 23, 25, 48}},
		{UDPType{16, 100, false, nil}, []int{0, 16, 1600}, []int{15, 17, 1616}},
		{UDPType{1, 1200, false, nil}, []int{0, 1, 1200}, []int{1201}},
		{UDPType{0, 0, true, nil}, []int{0}, []int{1}},
	}
	for _, c := range cases {
		for _, n := range c.ok {
			if !c.t.fits(n) {
				t.Errorf("%+v should fit %d", c.t, n)
			}
		}
		for _, n := range c.bad {
			if c.t.fits(n) {
				t.Errorf("%+v should not fit %d", c.t, n)
			}
		}
	}
	for _, v := range []struct {
		t  UDPType
		ok bool
	}{
		{UDPType{Size: 1 << 31, Max: 2}, false},
		{UDPType{Size: 0, Max: 5}, false},
		{UDPType{Size: 1, Max: 65473}, true},
		{UDPType{Size: 1, Max: 65474}, false},
	} {
		if (v.t.valid() == nil) != v.ok {
			t.Errorf("%+v: valid() = %v", v.t, v.t.valid())
		}
	}
}

func TestUDPCoreSetup(t *testing.T) {
	for _, tc := range []struct {
		key    string
		window time.Duration
	}{{"", 3 * time.Second}, {"xyz", 3 * time.Second}, {key128, 0}, {key128, 999 * time.Millisecond},
		{key128, 1500 * time.Millisecond}, {key128, (1 << 31) * time.Second}} {
		if _, err := newUDPCore(tc.key, tc.window, vectorTypes()); err == nil {
			t.Errorf("%q %v accepted", tc.key, tc.window)
		}
	}
	if _, err := newUDPCore(key128, time.Second, map[uint16]UDPType{1: {Size: 1 << 31, Max: 2}}); err == nil {
		t.Error("invalid type accepted")
	}
	a, b := vectorCore(t, time.Second), vectorCore(t, time.Second)
	if a.counter.Load() == b.counter.Load() {
		t.Error("equal counters")
	}
}

func TestUDPNoAlloc(t *testing.T) {
	c := vectorCore(t, 3*time.Second)
	buf, data := make([]byte, 100), vectorData()
	failed := 0
	if n := testing.AllocsPerRun(100, func() {
		pkt := c.seal(buf, vectorTime, 1, data)
		if _, _, err := c.open(pkt, vectorTime); err != nil {
			failed++
		}
	}); n != 0 || failed != 0 {
		t.Fatalf("%v allocations, %d failed opens", n, failed)
	}
}

type udpReceived struct {
	typ  uint16
	data []byte // a copy
	from netip.AddrPort
}

// udpTestTypes is the vector table with callbacks that report to out.
func udpTestTypes(out chan<- udpReceived) map[uint16]UDPType {
	m := vectorTypes()
	for id, t := range m {
		t.Callback = func(data []byte, from netip.AddrPort, u *UDP) {
			out <- udpReceived{id, append([]byte{}, data...), from}
		}
		m[id] = t
	}
	return m
}

func udpEndpoint(t *testing.T, types map[uint16]UDPType, onError func(error, netip.AddrPort)) *UDP {
	t.Helper()
	u := &UDP{AESKey: key128, Window: 3 * time.Second, Types: types, OnError: onError}
	if err := u.Listen("127.0.0.1:0"); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { u.Close() })
	return u
}

// udpPair returns two endpoints on loopback, a knows b as host "b". Both
// report to the same channel, the from address tells them apart.
func udpPair(t *testing.T, types func(out chan<- udpReceived) map[uint16]UDPType) (a, b *UDP, got <-chan udpReceived) {
	t.Helper()
	out := make(chan udpReceived, 4096)
	a = udpEndpoint(t, types(out), nil)
	b = udpEndpoint(t, types(out), nil)
	if err := a.SetHost("b", b.LocalAddr().String()); err != nil {
		t.Fatal(err)
	}
	return a, b, out
}

func udpWait(t *testing.T, ch <-chan udpReceived) udpReceived {
	t.Helper()
	select {
	case r := <-ch:
		return r
	case <-time.After(2 * time.Second):
		t.Fatal("nothing received")
	}
	return udpReceived{}
}

func udpAddr(u *UDP) netip.AddrPort { return u.LocalAddr().(*net.UDPAddr).AddrPort() }

var udpSamples = map[uint16][]byte{1: vectorData(), 2: make([]byte, 24), 3: {7, 8, 9}, 32768: {}}

func TestUDPRoundTrip(t *testing.T) {
	a, b, got := udpPair(t, udpTestTypes)
	for id, data := range udpSamples {
		if err := a.Send("b", id, data); err != nil {
			t.Fatal(id, err)
		}
		r := udpWait(t, got)
		if r.typ != id || !bytes.Equal(r.data, data) || r.from != udpAddr(a) {
			t.Fatalf("type %d: %+v", id, r)
		}
		if err := b.SendTo(r.from, id, r.data); err != nil {
			t.Fatal(id, err)
		}
		r = udpWait(t, got)
		if r.typ != id || !bytes.Equal(r.data, data) || r.from != udpAddr(b) {
			t.Fatalf("answer %d: %+v", id, r)
		}
	}
}

func TestUDPSendErrors(t *testing.T) {
	u := &UDP{AESKey: key128, Window: 3 * time.Second, Types: vectorTypes()}
	if err := u.Send("b", 3, []byte{1}); err != errNotConnected {
		t.Fatal("before Listen:", err)
	}
	if err := u.SendTo(netip.MustParseAddrPort("127.0.0.1:9"), 3, []byte{1}); err != errNotConnected {
		t.Fatal("before Listen:", err)
	}
	if err := u.Listen("127.0.0.1:0"); err != nil {
		t.Fatal(err)
	}
	if err := u.SetHost("b", "127.0.0.1:9"); err != nil {
		t.Fatal(err)
	}
	if err := u.Send("b", 99, nil); err == nil {
		t.Error("undefined type accepted")
	}
	if err := u.Send("b", 1, make([]byte, 15)); err != ErrUDPSize {
		t.Error("wrong length:", err)
	}
	if err := u.Send("b", 3, make([]byte, 1201)); err != ErrUDPSize {
		t.Error("too long:", err)
	}
	if err := u.Send("nobody", 3, []byte{1}); err == nil {
		t.Error("unknown host accepted")
	}
	if err := u.SetHost("c", "not an address"); err == nil {
		t.Error("bad address accepted")
	}
	u.Close()
	if err := u.Send("b", 3, []byte{1}); err != errNotConnected {
		t.Fatal("after Close:", err)
	}
}

func TestUDPHosts(t *testing.T) {
	a, b, got := udpPair(t, udpTestTypes)
	cOut := make(chan udpReceived, 4096)
	c := udpEndpoint(t, udpTestTypes(cOut), nil)
	stop := make(chan struct{})
	var wg sync.WaitGroup
	wg.Add(1)
	go func() { // sends while the table changes
		defer wg.Done()
		for {
			select {
			case <-stop:
				return
			default:
				a.Send("b", 3, []byte{1})
			}
		}
	}()
	for i := 0; i < 200; i++ {
		a.SetHost("b", c.LocalAddr().String())
		a.SetHost("b", b.LocalAddr().String())
		a.SetHost("x", b.LocalAddr().String())
		a.RemoveHost("x")
	}
	close(stop)
	wg.Wait()
	// the earlier packets of the concurrent phase come first, skip to the marker
	expect := func(ch <-chan udpReceived, marker byte) {
		t.Helper()
		for r := udpWait(t, ch); r.data[0] != marker; r = udpWait(t, ch) {
		}
	}
	a.SetHost("b", c.LocalAddr().String())
	if err := a.Send("b", 3, []byte{6}); err != nil {
		t.Fatal(err)
	}
	expect(cOut, 6)
	a.SetHost("b", b.LocalAddr().String())
	if err := a.Send("b", 3, []byte{5}); err != nil {
		t.Fatal(err)
	}
	expect(got, 5)
	if err := a.Send("x", 3, []byte{1}); err == nil {
		t.Fatal("removed host x still known")
	}
	a.RemoveHost("b")
	if err := a.Send("b", 3, []byte{1}); err == nil {
		t.Fatal("removed host still known")
	}
	a.RemoveHost("never there")
}

// udpRaw writes datagrams to u from a socket of its own.
func udpRaw(t *testing.T, u *UDP) *net.UDPConn {
	t.Helper()
	c, err := net.DialUDP("udp", nil, u.LocalAddr().(*net.UDPAddr))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	return c
}

func udpErrs(t *testing.T, types map[uint16]UDPType) (*UDP, chan error) {
	errs := make(chan error, 16)
	return udpEndpoint(t, types, func(err error, _ netip.AddrPort) { errs <- err }), errs
}

func udpWantErr(t *testing.T, errs <-chan error, want error) {
	t.Helper()
	select {
	case err := <-errs:
		if err != want {
			t.Fatalf("got %v, want %v", err, want)
		}
	case <-time.After(2 * time.Second):
		t.Fatalf("no error, want %v", want)
	}
}

func TestUDPDropsReported(t *testing.T) {
	types := udpTestTypes(make(chan udpReceived, 16))
	noHandler := types[3]
	noHandler.Callback = nil
	types[3] = noHandler
	b, errs := udpErrs(t, types)
	raw, sealer := udpRaw(t, b), vectorCore(t, 3*time.Second)
	buf := make([]byte, 2000)
	seal := func(now uint32, typ uint16, data []byte) []byte {
		return append([]byte{}, sealer.seal(buf, now, typ, data)...)
	}
	now := udpNow()
	flip := func(pkt []byte, i int) []byte { pkt[i] ^= 1; return pkt }
	for _, c := range []struct {
		pkt  []byte
		want error
	}{
		{make([]byte, 33), ErrUDPShort},
		{flip(seal(now, 32768, nil), 0), ErrUDPTable},
		{seal(now-10, 32768, nil), ErrUDPTime},
		{seal(now+10, 32768, nil), ErrUDPTime},
		{flip(seal(now, 32768, nil), 20), ErrUDPAuth},
		{seal(now, 99, nil), ErrUDPType},
		{seal(now, 1, []byte{1, 2, 3}), ErrUDPSize},
		{seal(now, 3, []byte{1}), ErrUDPNoHandler},
	} {
		if _, err := raw.Write(c.pkt); err != nil {
			t.Fatal(err)
		}
		udpWantErr(t, errs, c.want)
	}
}

func TestUDPOversized(t *testing.T) {
	out := make(chan udpReceived, 16)
	a := udpEndpoint(t, vectorTypes(), nil)
	b, errs := udpErrs(t, udpTestTypes(out))
	a.SetHost("b", b.LocalAddr().String())
	raw := udpRaw(t, b)
	for _, n := range []int{34 + 1200 + 1, 65507} {
		if _, err := raw.Write(make([]byte, n)); err != nil {
			if runtime.GOOS != "darwin" {
				t.Fatal(n, err)
			}
			t.Logf("%d bytes: %v", n, err) // macOS stops at 9216 bytes
			continue
		}
		udpWantErr(t, errs, ErrUDPSize)
	}
	largest := bytes.Repeat([]byte{0xA5}, 1200) // 1234 bytes on the wire, the largest packet of the table
	largest[0], largest[1199] = 4, 9
	if err := a.Send("b", 3, largest); err != nil {
		t.Fatal(err)
	}
	if r := udpWait(t, out); !bytes.Equal(r.data, largest) {
		t.Fatalf("largest packet: %d bytes", len(r.data))
	}
}

func TestUDPCallbackPanic(t *testing.T) {
	out := make(chan udpReceived, 16)
	types := udpTestTypes(out)
	ok := types[3].Callback
	tp := types[3]
	tp.Callback = func(data []byte, from netip.AddrPort, u *UDP) {
		if data[0] == 0xFF {
			panic("boom")
		}
		ok(data, from, u)
	}
	types[3] = tp
	a := udpEndpoint(t, vectorTypes(), nil)
	b, errs := udpErrs(t, types)
	a.SetHost("b", b.LocalAddr().String())
	a.Send("b", 3, []byte{0xFF})
	select {
	case err := <-errs:
		if s := err.Error(); !strings.Contains(s, "panic") || !strings.Contains(s, "boom") || !strings.Contains(s, "goroutine") {
			t.Fatal(s)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("no error")
	}
	a.Send("b", 3, []byte{1})
	if r := udpWait(t, out); r.data[0] != 1 {
		t.Fatalf("%+v", r)
	}
}

func TestUDPLifecycle(t *testing.T) {
	a, b, got := udpPair(t, udpTestTypes)
	if err := b.Listen("127.0.0.1:0"); err != errAlreadyListens {
		t.Fatal(err)
	}
	addr := b.LocalAddr().String()
	if err := b.Close(); err != nil {
		t.Fatal(err)
	}
	if b.LocalAddr() != nil {
		t.Fatal("address after Close")
	}
	if err := b.Close(); err != errNotConnected {
		t.Fatal("second Close:", err)
	}
	if err := b.Listen(addr); err != nil {
		t.Fatal(err)
	}
	if err := a.Send("b", 3, []byte{2}); err != nil {
		t.Fatal(err)
	}
	if r := udpWait(t, got); r.data[0] != 2 || r.from != udpAddr(a) {
		t.Fatalf("%+v", r)
	}
}

func TestUDPConcurrentSend(t *testing.T) {
	a := udpEndpoint(t, vectorTypes(), nil)
	sink, err := net.ListenUDP("udp", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer sink.Close()
	sink.SetReadBuffer(4 << 20)
	counters := make(chan uint64, 1600)
	go func() {
		buf := make([]byte, 100)
		for {
			n, err := sink.Read(buf)
			if err != nil {
				return
			}
			if n == 35 {
				counters <- binary.LittleEndian.Uint64(buf[8:])
			}
		}
	}()
	to := sink.LocalAddr().(*net.UDPAddr).AddrPort()
	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 200; i++ {
				if err := a.SendTo(to, 3, []byte{1}); err != nil {
					t.Error(err)
					return
				}
			}
		}()
	}
	wg.Wait()
	// Linux drops what overruns the receive buffer, which net.core.rmem_max
	// caps below 4 MiB; only the counters that arrive are compared.
	seen := map[uint64]bool{}
	for len(seen) < 1600 {
		select {
		case c := <-counters:
			if seen[c] {
				t.Fatalf("counter %x twice", c)
			}
			seen[c] = true
		case <-time.After(time.Second):
			if len(seen) == 0 {
				t.Fatal("no packet arrived")
			}
			return
		}
	}
}

type tCfgSet struct { // 16 bytes
	ID    uint64
	Value float64
}
type tSample struct { // 8 bytes
	Seq   uint32
	Port  uint16
	Flags uint16
}
type tPadded struct { // 16 in memory, 10 in fields
	A uint64
	B uint16
}
type tNested struct { // 16 bytes, no padding
	H [4]uint16
	S tSample
}

// typedPair returns two endpoints that share the table of Handle[tCfgSet] 1 and
// HandleSlice[tSample] 2; a knows b as host "b". Callbacks copy into the channels.
func typedPair(t *testing.T) (a, b *UDP, cfgs chan tCfgSet, samples chan []tSample, ma *UDPMsg[tCfgSet], sa *UDPSlice[tSample]) {
	t.Helper()
	cfgs, samples = make(chan tCfgSet, 16), make(chan []tSample, 16)
	mk := func() (*UDP, *UDPMsg[tCfgSet], *UDPSlice[tSample]) {
		u := &UDP{AESKey: key128, Window: 3 * time.Second}
		m, err := Handle(u, 1, func(m *tCfgSet, _ netip.AddrPort, _ *UDP) { cfgs <- *m })
		if err != nil {
			t.Fatal(err)
		}
		s, err := HandleSlice(u, 2, 100, func(s []tSample, _ netip.AddrPort, _ *UDP) {
			samples <- append([]tSample{}, s...)
		})
		if err != nil {
			t.Fatal(err)
		}
		if err := u.Listen("127.0.0.1:0"); err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { u.Close() })
		return u, m, s
	}
	a, ma, sa = mk()
	b, _, _ = mk()
	if err := a.SetHost("b", b.LocalAddr().String()); err != nil {
		t.Fatal(err)
	}
	return
}

func typedWait[T any](t *testing.T, ch <-chan T) T {
	t.Helper()
	select {
	case v := <-ch:
		return v
	case <-time.After(2 * time.Second):
		t.Fatal("nothing received")
	}
	panic("unreachable")
}

func TestUDPTypedRoundTrip(t *testing.T) {
	a, _, cfgs, samples, m, s := typedPair(t)
	if t1 := a.Types[1]; t1.Size != 16 || t1.Max != 1 || !t1.Fixed || a.Types[2].Size != 8 || a.Types[2].Max != 100 || a.Types[2].Fixed {
		t.Fatalf("table %+v", a.Types)
	}
	want := tCfgSet{ID: 0x0102030405060708, Value: 2.5}
	if err := m.Send("b", &want); err != nil {
		t.Fatal(err)
	}
	if got := typedWait(t, cfgs); got != want {
		t.Fatalf("got %+v", got)
	}
	wantS := []tSample{{1, 2, 3}, {4, 5, 6}, {7, 8, 9}}
	if err := s.SendTo(udpAddr(a), wantS); err != nil { // to itself, as a SendTo check
		t.Fatal(err)
	}
	if got := typedWait(t, samples); !slices.Equal(got, wantS) {
		t.Fatalf("got %+v", got)
	}
	if err := s.Send("b", make([]tSample, 101)); !errors.Is(err, ErrUDPSize) {
		t.Fatalf("101 elements: %v", err)
	}
}

func TestUDPTypedEmptySlice(t *testing.T) {
	_, _, _, samples, _, s := typedPair(t)
	for _, v := range [][]tSample{nil, {}} {
		if err := s.Send("b", v); err != nil {
			t.Fatal(err)
		}
		if got := typedWait(t, samples); len(got) != 0 {
			t.Fatalf("got %+v", got)
		}
	}
}

func TestUDPTypedRejects(t *testing.T) {
	fn := func(*tPadded, netip.AddrPort, *UDP) {}
	if _, err := Handle(&UDP{}, 1, fn); err == nil {
		t.Error("tPadded accepted")
	}
	rej := func(name string, err error) {
		t.Helper()
		if err == nil {
			t.Errorf("%s accepted", name)
		}
	}
	_, err := Handle[struct{ P *int }](&UDP{}, 1, nil)
	rej("pointer", err)
	_, err = Handle[struct{ S string }](&UDP{}, 1, nil)
	rej("string", err)
	_, err = Handle[struct{ N int }](&UDP{}, 1, nil)
	rej("int", err)
	_, err = Handle[struct{ B bool }](&UDP{}, 1, nil)
	rej("bool", err)
	_, err = Handle[struct{}](&UDP{}, 1, nil)
	rej("empty struct", err)
	_, err = HandleSlice[tSample](&UDP{}, 1, 0, nil)
	rej("max 0", err)
	_, err = HandleSlice[tSample](&UDP{}, 1, -1, nil)
	rej("max -1", err)
	_, err = Handle[[70000]byte](&UDP{}, 1, nil)
	rej("too big for a datagram", err)
	u := &UDP{}
	if _, err = Handle[tCfgSet](u, 1, nil); err != nil {
		t.Fatal(err)
	}
	_, err = HandleSlice[tSample](u, 1, 10, nil)
	rej("duplicate id", err)
	if cb := u.Types[1].Callback; cb != nil {
		t.Error("nil callback stored")
	}
	u.AESKey, u.Window = key128, 3*time.Second
	if err := u.Listen("127.0.0.1:0"); err != nil {
		t.Fatal(err)
	}
	defer u.Close()
	_, err = HandleSlice[tSample](u, 2, 10, nil)
	rej("registration after Listen", err)
}

func TestUDPTypedAccepts(t *testing.T) {
	u := &UDP{}
	if _, err := Handle[tNested](u, 1, nil); err != nil {
		t.Error("tNested", err)
	}
	if _, err := Handle[[16]byte](u, 2, nil); err != nil {
		t.Error("[16]byte", err)
	}
	if _, err := Handle[uint32](u, 3, nil); err != nil {
		t.Error("uint32", err)
	}
	if u.Types[1].Size != 16 || u.Types[2].Size != 16 || u.Types[3].Size != 4 {
		t.Errorf("sizes %+v", u.Types)
	}
}

func TestUDPTypedWire(t *testing.T) {
	a, b := &UDP{AESKey: key128, Window: 3 * time.Second}, &UDP{AESKey: key128, Window: 3 * time.Second}
	m, err := Handle[tCfgSet](a, 1, nil)
	if err != nil {
		t.Fatal(err)
	}
	got := make(chan []byte, 1)
	b.Types = map[uint16]UDPType{1: {Size: 16, Max: 1, Fixed: true, Callback: func(d []byte, _ netip.AddrPort, _ *UDP) {
		got <- append([]byte{}, d...)
	}}}
	for _, u := range []*UDP{a, b} {
		if err := u.Listen("127.0.0.1:0"); err != nil {
			t.Fatal(err)
		}
		defer u.Close()
	}
	if err := m.SendTo(udpAddr(b), &tCfgSet{ID: 1, Value: 1}); err != nil {
		t.Fatal(err)
	}
	want := []byte{1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xf0, 0x3f}
	select {
	case d := <-got:
		if !bytes.Equal(d, want) {
			t.Fatalf("%x", d)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("nothing received")
	}
}
