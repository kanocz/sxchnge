package sxchange

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"maps"
	"net"
	"net/netip"
	"runtime/debug"
	"slices"
	"sync"
	"sync/atomic"
	"time"
	"unsafe"
)

// The wire format is described in PROTOCOL.md, section UDP.
const (
	udpOverhead   = 34    // table tag, time, counter, type id, GCM tag
	udpMaxPayload = 65507 // largest UDP payload over IPv4
	udpLabel      = "sxchnge udp 1"
)

// One error per step of the receiver: reporting them allocates nothing.
var (
	ErrUDPShort     = errors.New("udp: packet shorter than 34 bytes")
	ErrUDPTable     = errors.New("udp: different type table")
	ErrUDPTime      = errors.New("udp: time outside the window")
	ErrUDPAuth      = errors.New("udp: message authentication failed")
	ErrUDPType      = errors.New("udp: type is not in the table")
	ErrUDPSize      = errors.New("udp: data length does not fit the type")
	ErrUDPNoHandler = errors.New("udp: type has no handler")
)

// UDPCB is called for a message. data points into the receive buffer and is
// valid until the callback returns.
type UDPCB func(data []byte, from netip.AddrPort, u *UDP)

// UDPType describes one message type: Size bytes per element, up to Max
// elements, exactly Max with Fixed.
type UDPType struct {
	Size     uint32
	Max      uint32
	Fixed    bool
	Callback UDPCB // nil: the type is only sent
}

// valid checks the entry itself.
func (t UDPType) valid() error {
	if t.Size == 0 && !t.Fixed {
		return errors.New("udp: Size 0 needs Fixed")
	}
	if uint64(t.Size)*uint64(t.Max)+udpOverhead > udpMaxPayload {
		return fmt.Errorf("udp: Size %d * Max %d does not fit one datagram", t.Size, t.Max)
	}
	return nil
}

// fits tells whether n bytes of data are a valid message of the type.
func (t UDPType) fits(n int) bool {
	if t.Fixed {
		return uint64(n) == uint64(t.Size)*uint64(t.Max)
	}
	return t.Size >= 1 && uint64(n)%uint64(t.Size) == 0 && uint64(n)/uint64(t.Size) <= uint64(t.Max)
}

// udpTableHash is SHA-256 of the label and the entries in ascending id order.
// The callbacks are not part of it.
func udpTableHash(types map[uint16]UDPType) [32]byte {
	ids := make([]uint16, 0, len(types))
	for id := range types {
		ids = append(ids, id)
	}
	slices.Sort(ids)
	b := []byte(udpLabel)
	for _, id := range ids {
		t := types[id]
		b = binary.LittleEndian.AppendUint16(b, id)
		b = binary.LittleEndian.AppendUint32(b, t.Size)
		b = binary.LittleEndian.AppendUint32(b, t.Max)
		if t.Fixed {
			b = append(b, 1)
		} else {
			b = append(b, 0)
		}
	}
	return sha256.Sum256(b)
}

// udpCore turns (time, counter, type, data) into a packet and back.
type udpCore struct {
	aead    cipher.AEAD
	tag     [4]byte
	window  uint32 // seconds
	counter atomic.Uint64
}

func newUDPCore(aesKey string, window time.Duration, types map[uint16]UDPType) (*udpCore, error) {
	if aesKey == "" {
		return nil, errors.New("udp: AESKey is required")
	}
	if window < time.Second || window%time.Second != 0 || window > (1<<31-1)*time.Second {
		return nil, errors.New("udp: Window must be whole seconds, from 1 to 2^31-1")
	}
	psk, err := decodeKey(aesKey)
	if nil != err {
		return nil, err
	}
	for id, t := range types {
		if err := t.valid(); nil != err {
			return nil, fmt.Errorf("type %d: %w", id, err)
		}
	}
	hash := udpTableHash(types)
	mac := hmac.New(sha256.New, psk)
	mac.Write(hash[:])
	block, err := aes.NewCipher(mac.Sum(nil))
	if nil != err {
		return nil, err
	}
	c := &udpCore{window: uint32(window / time.Second)}
	if c.aead, err = cipher.NewGCM(block); nil != err {
		return nil, err
	}
	copy(c.tag[:], hash[:])
	var r [8]byte
	if _, err = rand.Read(r[:]); nil != err {
		return nil, err
	}
	c.counter.Store(binary.LittleEndian.Uint64(r[:]))
	return c, nil
}

// seal writes the packet into buf[:34+len(data)] and returns that slice.
func (c *udpCore) seal(buf []byte, now uint32, msgType uint16, data []byte) []byte {
	n := len(data)
	copy(buf, c.tag[:])
	binary.LittleEndian.PutUint32(buf[4:], now)
	binary.LittleEndian.PutUint64(buf[8:], c.counter.Add(1)-1)
	copy(buf[16:], data)
	binary.LittleEndian.PutUint16(buf[16+n:], msgType)
	c.aead.Seal(buf[16:16], buf[4:16], buf[16:18+n], nil)
	return buf[:udpOverhead+n]
}

// open does receiver steps 1 to 4 in place; data is pkt[16:len(pkt)-18].
func (c *udpCore) open(pkt []byte, now uint32) (msgType uint16, data []byte, err error) {
	if len(pkt) < udpOverhead {
		return 0, nil, ErrUDPShort
	}
	if [4]byte(pkt) != c.tag {
		return 0, nil, ErrUDPTable
	}
	if now-binary.LittleEndian.Uint32(pkt[4:])+c.window > 2*c.window {
		return 0, nil, ErrUDPTime
	}
	if _, err = c.aead.Open(pkt[16:16], pkt[4:16], pkt[16:], nil); nil != err {
		return 0, nil, ErrUDPAuth
	}
	n := len(pkt) - udpOverhead
	return binary.LittleEndian.Uint16(pkt[16+n:]), pkt[16 : 16+n], nil
}

// udpNow is the clock of the endpoint; tests replace it.
var udpNow = func() uint32 { return uint32(time.Now().Unix()) }

// UDP is the endpoint of the UDP mode. Set the exported fields before Listen.
type UDP struct {
	AESKey string
	Window time.Duration // whole seconds, at least one
	Types  map[uint16]UDPType
	// OnError is optional: dropped packets, socket errors and a panic in a
	// callback. Without it a panic in a callback is recovered and discarded.
	OnError func(err error, from netip.AddrPort)

	mu     sync.Mutex // Listen and Close
	run    atomic.Pointer[udpRun]
	hostMu sync.Mutex // writers of hosts
	hosts  atomic.Pointer[map[string]netip.AddrPort]
}

// udpRun is the state between Listen and Close.
type udpRun struct {
	core  *udpCore
	conn  *net.UDPConn
	types map[uint16]UDPType
	pool  sync.Pool // *[]byte of the largest packet
	buf   []byte    // receive buffer, one byte longer than the largest packet
	done  chan struct{}
}

// Listen binds addr, starts the read loop and returns.
func (u *UDP) Listen(addr string) error {
	u.mu.Lock()
	defer u.mu.Unlock()
	if u.run.Load() != nil {
		return errAlreadyListens
	}
	core, err := newUDPCore(u.AESKey, u.Window, u.Types)
	if nil != err {
		return err
	}
	laddr, err := net.ResolveUDPAddr("udp", addr)
	if nil != err {
		return err
	}
	r := &udpRun{core: core, types: maps.Clone(u.Types), done: make(chan struct{})}
	largest := udpOverhead
	for _, t := range r.types {
		largest = max(largest, udpOverhead+int(uint64(t.Size)*uint64(t.Max)))
	}
	r.pool.New = func() any { b := make([]byte, largest); return &b }
	words := make([]uint64, (largest+1+7)/8) // 8-aligned, so that the data of a packet is too
	r.buf = unsafe.Slice((*byte)(unsafe.Pointer(&words[0])), largest+1)
	if r.conn, err = net.ListenUDP("udp", laddr); nil != err {
		return err
	}
	u.run.Store(r)
	go u.loop(r)
	return nil
}

// Close stops the read loop and waits for it. Do not call it from a callback
// or from OnError: both run in the read loop.
func (u *UDP) Close() error {
	u.mu.Lock()
	defer u.mu.Unlock()
	r := u.run.Swap(nil)
	if r == nil {
		return errNotConnected
	}
	err := r.conn.Close()
	<-r.done
	return err
}

// LocalAddr is the bound address, nil when not listening.
func (u *UDP) LocalAddr() net.Addr {
	if r := u.run.Load(); r != nil {
		return r.conn.LocalAddr()
	}
	return nil
}

// SetHost adds or replaces a host and resolves addr now.
func (u *UDP) SetHost(id, addr string) error {
	a, err := net.ResolveUDPAddr("udp", addr)
	if nil != err {
		return err
	}
	ap := a.AddrPort()
	ap = netip.AddrPortFrom(ap.Addr().Unmap(), ap.Port())
	u.hostMu.Lock()
	defer u.hostMu.Unlock()
	m := map[string]netip.AddrPort{}
	if old := u.hosts.Load(); old != nil {
		m = maps.Clone(*old)
	}
	m[id] = ap
	u.hosts.Store(&m)
	return nil
}

// RemoveHost forgets a host.
func (u *UDP) RemoveHost(id string) {
	u.hostMu.Lock()
	defer u.hostMu.Unlock()
	old := u.hosts.Load()
	if old == nil {
		return
	}
	m := maps.Clone(*old)
	delete(m, id)
	u.hosts.Store(&m)
}

// Send sends one message to a host set with SetHost.
func (u *UDP) Send(host string, msgType uint16, data []byte) error {
	r := u.run.Load()
	if r == nil {
		return errNotConnected
	}
	var addr netip.AddrPort
	ok := false
	if m := u.hosts.Load(); m != nil {
		addr, ok = (*m)[host]
	}
	if !ok {
		return fmt.Errorf("udp: unknown host %q", host)
	}
	return r.send(addr, msgType, data)
}

// SendTo sends one message to addr.
func (u *UDP) SendTo(addr netip.AddrPort, msgType uint16, data []byte) error {
	r := u.run.Load()
	if r == nil {
		return errNotConnected
	}
	return r.send(addr, msgType, data)
}

func (r *udpRun) send(addr netip.AddrPort, msgType uint16, data []byte) error {
	t, ok := r.types[msgType]
	if !ok {
		return fmt.Errorf("udp: type %d is not in the table", msgType)
	}
	if !t.fits(len(data)) {
		return ErrUDPSize
	}
	bp := r.pool.Get().(*[]byte)
	_, err := r.conn.WriteToUDPAddrPort(r.core.seal(*bp, udpNow(), msgType, data), addr)
	r.pool.Put(bp)
	return err
}

func (u *UDP) report(err error, from netip.AddrPort) {
	if u.OnError != nil {
		u.OnError(err, from)
	}
}

// loop reads datagrams until the socket is closed.
// ponytail: a socket error that repeats without pause spins the loop, add a back-off if it is seen.
func (u *UDP) loop(r *udpRun) {
	defer close(r.done)
	for {
		n, from, err := r.conn.ReadFromUDPAddrPort(r.buf)
		if nil != err {
			if errors.Is(err, net.ErrClosed) {
				return
			}
			u.report(err, netip.AddrPort{})
			continue
		}
		from = netip.AddrPortFrom(from.Addr().Unmap(), from.Port())
		if n == len(r.buf) { // the datagram may have been cut
			u.report(ErrUDPSize, from)
			continue
		}
		u.receive(r.buf[:n], from)
	}
}

// receive does the steps of the receiver list for one datagram; pkt is in the 8-aligned buffer.
func (u *UDP) receive(pkt []byte, from netip.AddrPort) {
	r := u.run.Load()
	if r == nil {
		return
	}
	msgType, data, err := r.core.open(pkt, udpNow())
	if nil != err {
		u.report(err, from)
		return
	}
	t, ok := r.types[msgType]
	switch {
	case !ok:
		u.report(ErrUDPType, from)
	case !t.fits(len(data)):
		u.report(ErrUDPSize, from)
	case t.Callback == nil:
		u.report(ErrUDPNoHandler, from)
	default:
		u.call(t.Callback, data, from)
	}
}

// call runs a callback; a panic goes to OnError and the loop goes on.
func (u *UDP) call(cb UDPCB, data []byte, from netip.AddrPort) {
	defer func() {
		if p := recover(); p != nil {
			u.report(fmt.Errorf("udp: panic in callback: %v\n%s", p, debug.Stack()), from)
		}
	}()
	cb(data, from, u)
}
