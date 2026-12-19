package main

import (
	"log"
	"net/netip"
	"os"
	"os/signal"
	"syscall"
	"time"

	sxchange "github.com/kanocz/sxchnge/v2/go"
)

// ids 1 and 2 go from ctl to node, 32769 from node to ctl
const (
	typeCfgSet  = 1
	typeSamples = 2
	typeCfgAck  = 32769
)

// no padding: the structs are sent as they are in memory
type cfgSet struct {
	ID    uint64
	Value float64
}

type sample struct {
	Seq   uint32
	Port  uint16
	Flags uint16
}

type cfgAck struct {
	ID uint64
}

// Usage: udp-example node|ctl <AES key in hex>. node binds 127.0.0.1:3457, ctl
// 127.0.0.1:3458.
func main() {
	if len(os.Args) != 3 || (os.Args[1] != "node" && os.Args[1] != "ctl") {
		log.Fatal("usage: udp-example node|ctl <AES key in hex>")
	}
	node := os.Args[1] == "node"

	u := &sxchange.UDP{
		AESKey:  os.Args[2],
		Window:  3 * time.Second,
		Types:   map[uint16]sxchange.UDPType{},
		OnError: func(err error, from netip.AddrPort) { log.Printf("dropped packet from %v: %v", from, err) },
	}

	var cfgAckMsg *sxchange.UDPMsg[cfgAck]
	var cfgSetMsg *sxchange.UDPMsg[cfgSet]
	var samplesMsg *sxchange.UDPSlice[sample]
	var err error
	if node {
		cfgAckMsg, err = sxchange.Handle[cfgAck](u, typeCfgAck, nil)
		if nil == err {
			_, err = sxchange.Handle(u, typeCfgSet, func(m *cfgSet, from netip.AddrPort, _ *sxchange.UDP) {
				log.Printf("cfg_set received: id %d, value %f", m.ID, m.Value)
				if err := cfgAckMsg.SendTo(from, &cfgAck{ID: m.ID}); nil != err {
					log.Println(err)
				}
			})
		}
		if nil == err {
			_, err = sxchange.HandleSlice(u, typeSamples, 100, func(s []sample, _ netip.AddrPort, _ *sxchange.UDP) {
				var last uint32 // 0 for an empty message, as in the C node
				if len(s) > 0 {
					last = s[len(s)-1].Seq
				}
				log.Printf("samples received: %d, last seq %d", len(s), last)
			})
		}
	} else {
		cfgSetMsg, err = sxchange.Handle[cfgSet](u, typeCfgSet, nil)
		if nil == err {
			samplesMsg, err = sxchange.HandleSlice[sample](u, typeSamples, 100, nil)
		}
		if nil == err {
			_, err = sxchange.Handle(u, typeCfgAck, func(m *cfgAck, _ netip.AddrPort, _ *sxchange.UDP) {
				log.Printf("cfg_ack received: id %d", m.ID)
			})
		}
	}
	if nil != err {
		log.Fatal("Error registering types:", err)
	}

	local, peer := "127.0.0.1:3458", "127.0.0.1:3457"
	if node {
		local, peer = peer, local
	}
	if err := u.SetHost("peer", peer); nil != err {
		log.Fatal(err)
	}
	if err := u.Listen(local); nil != err {
		log.Fatal("Error listening:", err)
	}

	if !node {
		time.Sleep(500 * time.Millisecond)
		if err := cfgSetMsg.Send("peer", &cfgSet{ID: 333, Value: 12.345678}); nil != err {
			log.Println(err)
		}
		if err := samplesMsg.Send("peer", []sample{{1, 80, 0}, {2, 443, 0}, {3, 53, 0}}); nil != err {
			log.Println(err)
		}
	}

	log.Println("All done, waiting for Ctrl-C")
	exitChan := make(chan os.Signal, 1)
	signal.Notify(exitChan, syscall.SIGTERM, syscall.SIGINT)
	<-exitChan
}
