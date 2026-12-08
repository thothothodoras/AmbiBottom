#!/bin/bash
# v0.71 (ultra review): after a WLED 16 build, the mbedTLS TLS objects must come from lib/AmbiSslOut (2 KB
# outgoing buffers), not silently from the framework (16 KB). Usage: tools/check_ambissl.sh [pio build dir]
B=${1:-$HOME/wled-16/src/.pio/build/atoms3_ambibottom}
n=$(find "$B" -path '*AmbiSslOut*' -name 'ssl_*.c.o' 2>/dev/null | wc -l)
if [ "$n" -ge 8 ]; then echo "AmbiSslOut: $n ssl_*.o built - OK"; else echo "AmbiSslOut: only $n ssl_*.o in $B - the 2 KB TLS buffers are NOT in this build"; exit 1; fi
