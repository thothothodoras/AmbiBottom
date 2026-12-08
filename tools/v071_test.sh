#!/bin/bash
# v0.71 (ultra review fixes): what the simulator can show - a long /api path is logged cut to 96 characters.
# (The /json cfg guard, CORS, calib upload, camera buffer, IP change, test colour and Demo fixes are usermod
# code: checked on the ESP after the flash, see HANDOFF.)
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18537; SPORT=21947; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
LONG=$(python3 -c "print('x'*3000)")
for i in 1 2 3; do curl -s -o /dev/null "$H/api/$LONG$i"; done
check "a 3 KB /api path is logged cut (every log line < 200 characters)" "[ \"\$(curl -s $H/ambi/api/log | python3 -c 'import json,sys;d=json.load(sys.stdin);L=d.get(\"lines\") if isinstance(d,dict) else d;print(max(len(l[\"e\"]) for l in L))' )\" -lt 200 ]"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
