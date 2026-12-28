#!/bin/bash
# tcd's transcoder link without a reflector (group ambemany): tools/tcd_link.py in the image
# tcd-fake, with no network, on the first codec plugin of the stack's tcd-a.
#   tools/tcd_link_run.sh <stack>       1 when a check failed
cd "$(dirname "$0")/.."
plugin=$(sed -nE 's/^[[:space:]]*CodecPlugin[[:space:]]*=[[:space:]]*([^[:space:]#]*\.so).*/\1/p' "out/stacks/$1/config/tcd-a/tcd.ini" | head -1)
exec docker run --rm --name "e2e-$1-link" --network none -v "$(pwd)/tools/tcd_link.py:/tcd_link.py:ro" \
    -e LD_PRELOAD=/usr/local/lib/fake_serial_shim.so "tcd-fake:${E2E_TAG:-latest}" python3 /tcd_link.py "$plugin"
