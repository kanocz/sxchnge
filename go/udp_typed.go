package sxchange

import (
	"errors"
	"fmt"
	"net/netip"
	"reflect"
	"unsafe"
)

// UDPMsg sends and receives one value of T per message.
type UDPMsg[T any] struct {
	u  *UDP
	id uint16
}

// UDPSlice sends and receives a slice of T per message.
type UDPSlice[T any] struct {
	u  *UDP
	id uint16
}

// plainSize is the sum of the sizes of the leaves of t, or an error for a kind
// that has no fixed layout on the wire.
func plainSize(t reflect.Type) (uintptr, error) {
	switch t.Kind() {
	case reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64,
		reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64,
		reflect.Float32, reflect.Float64:
		return t.Size(), nil
	case reflect.Array:
		n, err := plainSize(t.Elem())
		return n * uintptr(t.Len()), err
	case reflect.Struct:
		var sum uintptr
		for i := range t.NumField() {
			n, err := plainSize(t.Field(i).Type)
			if nil != err {
				return 0, err
			}
			sum += n
		}
		return sum, nil
	}
	return 0, fmt.Errorf("udp: %s has kind %s, which is not allowed", t, t.Kind())
}

// register checks T and adds the table entry; call it before Listen.
func register[T any](u *UDP, id uint16, max uint32, fixed bool, cb UDPCB) error {
	typ := reflect.TypeFor[T]()
	size, err := plainSize(typ)
	switch {
	case nil != err:
		return err
	case size != typ.Size():
		return fmt.Errorf("udp: %s has padding", typ)
	case size == 0:
		return fmt.Errorf("udp: %s has size 0", typ)
	case size > udpMaxPayload-udpOverhead:
		return fmt.Errorf("udp: %s of %d bytes does not fit one datagram", typ, size)
	}
	if v := uint16(1); *(*byte)(unsafe.Pointer(&v)) != 1 {
		return errors.New("udp: typed messages need a little-endian host")
	}
	u.mu.Lock()
	defer u.mu.Unlock()
	if u.run.Load() != nil {
		return errAlreadyListens
	}
	if _, dup := u.Types[id]; dup {
		return fmt.Errorf("udp: type %d is already registered", id)
	}
	if u.Types == nil {
		u.Types = map[uint16]UDPType{}
	}
	u.Types[id] = UDPType{Size: uint32(size), Max: max, Fixed: fixed, Callback: cb}
	return nil
}

// Handle registers id as one value of T. T must have no padding. cb may be nil
// for a type that is only sent. *m points into the receive buffer and is valid
// until cb returns.
func Handle[T any](u *UDP, id uint16, cb func(m *T, from netip.AddrPort, u *UDP)) (*UDPMsg[T], error) {
	var wrap UDPCB
	if cb != nil {
		// The cast is aligned because the receive buffer is 8-aligned and data starts at offset 16 (see Listen).
		wrap = func(data []byte, from netip.AddrPort, u *UDP) {
			cb((*T)(unsafe.Pointer(unsafe.SliceData(data))), from, u)
		}
	}
	if err := register[T](u, id, 1, true, wrap); nil != err {
		return nil, err
	}
	return &UDPMsg[T]{u, id}, nil
}

// HandleSlice registers id as 0 to max values of T. T must have no padding. s
// points into the receive buffer and is valid until cb returns.
func HandleSlice[T any](u *UDP, id uint16, max int, cb func(s []T, from netip.AddrPort, u *UDP)) (*UDPSlice[T], error) {
	if max < 1 || max > udpMaxPayload {
		return nil, fmt.Errorf("udp: max %d is outside 1 to %d", max, udpMaxPayload)
	}
	var wrap UDPCB
	if cb != nil {
		// The cast is aligned because the receive buffer is 8-aligned and data starts at offset 16 (see Listen).
		wrap = func(data []byte, from netip.AddrPort, u *UDP) {
			s := []T{}
			if len(data) > 0 {
				s = unsafe.Slice((*T)(unsafe.Pointer(unsafe.SliceData(data))), len(data)/int(unsafe.Sizeof(*new(T))))
			}
			cb(s, from, u)
		}
	}
	if err := register[T](u, id, uint32(max), false, wrap); nil != err {
		return nil, err
	}
	return &UDPSlice[T]{u, id}, nil
}

func (m *UDPMsg[T]) bytes(v *T) []byte {
	return unsafe.Slice((*byte)(unsafe.Pointer(v)), unsafe.Sizeof(*v))
}

// Send sends v to a host set with SetHost.
func (m *UDPMsg[T]) Send(host string, v *T) error { return m.u.Send(host, m.id, m.bytes(v)) }

// SendTo sends v to addr.
func (m *UDPMsg[T]) SendTo(addr netip.AddrPort, v *T) error {
	return m.u.SendTo(addr, m.id, m.bytes(v))
}

func (s *UDPSlice[T]) bytes(v []T) []byte {
	var z T
	return unsafe.Slice((*byte)(unsafe.Pointer(unsafe.SliceData(v))), uintptr(len(v))*unsafe.Sizeof(z))
}

// Send sends v to a host set with SetHost.
func (s *UDPSlice[T]) Send(host string, v []T) error { return s.u.Send(host, s.id, s.bytes(v)) }

// SendTo sends v to addr.
func (s *UDPSlice[T]) SendTo(addr netip.AddrPort, v []T) error {
	return s.u.SendTo(addr, s.id, s.bytes(v))
}
