#!/bin/sh
# Interop check of the examples: C client -> Go server, Go client -> C server,
# C client -> C server. Runs twice: the C side built with ENCRYPTION=1 and an
# AES key, then the default C build without a key. The encrypted round also runs
# the UDP examples in the same three pairs. Needs ports 3456, 3457 and 3458 free.
# The libraries have their own tests: "go test ./go/" and "make -C c test".
set -e
cd "$(dirname "$0")"

tmp=$(mktemp -d)
pids=
trap 'kill $pids 2>/dev/null || true; rm -rf "$tmp"' EXIT

go build -o "$tmp/go-server" ./go/example/server
go build -o "$tmp/go-client" ./go/example/client
go build -o "$tmp/go-udp" ./go/example/udp

# check NAME SERVER CLIENT PATTERN...: every pattern must be in the server log.
# $key, when set, is passed to both sides.
check() {
  name=$1 server=$2 client=$3
  shift 3

  "$server" $key >"$tmp/log" 2>&1 &
  pids=$!
  sleep 1
  "$client" $key >"$tmp/client.log" 2>&1 &
  pids="$pids $!"
  # the whole exchange takes a fraction of a second; every program writes its
  # log line by line
  sleep 2
  kill $pids 2>/dev/null || true
  wait $pids 2>/dev/null || true
  pids=

  for pattern; do
    if ! grep -q "$pattern" "$tmp/log"; then
      echo "--- server log"
      cat "$tmp/log"
      echo "--- client log"
      cat "$tmp/client.log"
      echo "interop FAILED: $name ($mode): no '$pattern' in the server log"
      exit 1
    fi
  done
  echo "interop OK: $name ($mode)"
}

# check_udp NAME NODE CTL: the node log needs both lines, the ctl log the answer.
# $key is passed to both sides; the Go program also takes the role.
check_udp() {
  name=$1 node=$2 ctl=$3
  case $node in *go-udp) nrole=node ;; *) nrole= ;; esac
  case $ctl in *go-udp) crole=ctl ;; *) crole= ;; esac

  "$node" $nrole $key >"$tmp/log" 2>&1 &
  pids=$!
  sleep 1
  "$ctl" $crole $key >"$tmp/client.log" 2>&1 &
  pids="$pids $!"
  # ctl sends half a second after its start
  sleep 2
  kill $pids 2>/dev/null || true
  wait $pids 2>/dev/null || true
  pids=

  for f in "$tmp/log:cfg_set received: id 333, value 12.345678" \
    "$tmp/log:samples received: 3, last seq 3" \
    "$tmp/client.log:cfg_ack received: id 333"; do
    if ! grep -q "${f#*:}" "${f%%:*}"; then
      echo "--- node log"
      cat "$tmp/log"
      echo "--- ctl log"
      cat "$tmp/client.log"
      echo "interop FAILED: $name ($mode): no '${f#*:}' in the log"
      exit 1
    fi
  done
  echo "interop OK: $name ($mode)"
}

# round MODE MAKE_ARGUMENT KEY: rebuilds the C side and checks the three pairs
round() {
  mode=$1 key=$3
  make -B -C c $2
  make -B -C c/example/client $2
  make -B -C c/example/server $2
  [ "$2" ] && make -B -C c/example/udp

  check "C client -> Go server" "$tmp/go-server" c/example/client/client-example \
    'String message received: Hello world!' \
    'Received somedata: &{ID:333 Value:12.345678}'

  check "Go client -> C server" c/example/server/server-example "$tmp/go-client" \
    'String received: Hello, world!' \
    'SomeData received: ID: 123, Value: 3.141593' \
    'JSON received: {"ID":345,"Value":2.718281828459045}'

  check "C client -> C server" c/example/server/server-example c/example/client/client-example \
    'String received: Hello world!' \
    'SomeData received: ID: 333, Value: 12.345678'

  # the UDP mode exists only with encryption
  if [ "$key" ]; then
    check_udp "C UDP ctl -> Go UDP node" "$tmp/go-udp" c/example/udp/udp-ctl
    check_udp "Go UDP ctl -> C UDP node" c/example/udp/udp-node "$tmp/go-udp"
    check_udp "C UDP ctl -> C UDP node" c/example/udp/udp-node c/example/udp/udp-ctl
  fi
}

round encrypted ENCRYPTION=1 00112233445566778899AABBCCDDEEFF
round plain "" "" # last, so the tree is left with the default build
