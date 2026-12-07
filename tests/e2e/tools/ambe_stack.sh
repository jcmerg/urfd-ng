#!/bin/bash
# The ambe group: tcd-a of a stack replaced by a tcd with a pretend DV3003
# (tools/fake_ambe.py, image tcd-fake from build.sh) in urfd-a's network namespace.
#   tools/ambe_stack.sh up <stack> [<n> [3000]]   after ./stack.sh up <stack> <octet>
#   tools/ambe_stack.sh down <stack>       before ./stack.sh down <stack>
# One stick (the default): tcd.ini is the stack's tcd-a one with
# "DeviceSerial = <the pretend stick> mixed", the stick takes commands on UDP 4999
# (see tests/test_ambe.py). n sticks (a board like the USB-3012 has four): n
# pretend DV3003 without "mixed", on UDP 4999, 5000, ... (tests/test_ambe_many.py);
# with 3000 n pretend single channel DV3000 (named like the clones, FT230X).
set -e
cd "$(dirname "$0")/.."
cmd=$1; name=$2; count=${3:-1}; kind=${4:-3003}
proj="e2e-$name"
dir="out/stacks/$name/ambe"
# the by-id name of pretend stick i: ports of a USB-3012, or DV3000 clones
stickname() {
    if [ "$kind" = 3000 ]; then echo "usb-FTDI_FT230X_Basic_UART_FAKE300$1-if00-port0"
    else echo "usb-FTDI_USB-3012_FAKE3012-if0$1-port0"; fi
}
chans=3; [ "$kind" = 3000 ] && chans=1
case "$cmd" in
up)
    mkdir -p "$dir"
    # D-Star and DMR on the sticks: a codec plugin's CodecDStar/CodecDMR lines left out
    { grep -vE '^[[:space:]]*(DeviceSerial|CodecDStar|CodecDMR)[[:space:]]*=' "out/stacks/$name/config/tcd-a/tcd.ini"
      if [ "$count" = 1 ]; then
          echo "DeviceSerial = usb-FTDI_DVstick-33_FAKE3003-if00-port0 mixed"
      else
          for i in $(seq 0 $((count - 1))); do echo "DeviceSerial = $(stickname $i)"; done
      fi; } > "$dir/tcd.ini"
    if [ "$count" = 1 ]; then
        sticks='fake_ambe.py usb-FTDI_DVstick-33_FAKE3003-if00-port0 --channels 3 --answer-voice 1e9 --tty ttyUSB8 --control 4999 &'
    else
        sticks=""
        for i in $(seq 0 $((count - 1))); do
            sticks="$sticks fake_ambe.py $(stickname $i) --channels $chans --answer-voice 1e9 --tty ttyUSB$((20 + i)) --control $((4999 + i)) > /tmp/fake$i.log 2>&1 &"
        done
    fi
    docker stop "$proj-tcd-a-1" >/dev/null
    docker rm -f "$proj-ambe" >/dev/null 2>&1 || true
    docker run -d --name "$proj-ambe" --network "container:$proj-urfd-a-1" -v "$(pwd)/$dir:/cfg" \
        -e LD_PRELOAD=/usr/local/lib/fake_serial_shim.so "tcd-fake:${E2E_TAG:-latest}" sh -c \
        "$sticks sleep 1; exec tcd /cfg/tcd.ini" >/dev/null
    for i in $(seq 1 30); do
        docker logs "$proj-ambe" 2>&1 | grep -q "successfully started" && break
        sleep 1
    done
    docker logs "$proj-ambe" 2>&1 | grep -E "Mixed mode|AMBE devices|Module A|successfully started"
    ;;
down)
    docker logs "$proj-ambe" > "$dir/tcd.log" 2>&1 || true
    docker rm -f "$proj-ambe" >/dev/null 2>&1 || true
    ;;
*) echo "usage: $0 up|down <stack>"; exit 1 ;;
esac
