#!/bin/bash
# v0.67: internal_gain (1..8, clamped) and dark_white over the strip API, saved across a restart.
# (The glide out of black, partly black frames and the dark white point are unit-tested in test_shared_pipeline.)
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18533; SPORT=21943; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip
check "defaults: gain 1, dark_white off" "[ \"\$(curl -s $S | js 'd[\"settings\"][\"internal_gain\"],d[\"settings\"][\"dark_white\"]')\" = '1 False' ]"
check "set gain 3.5 + dark_white" "[ \"\$(curl -s -XPOST -d '{\"internal_gain\":3.5,\"dark_white\":true}' $S | js 'd[\"settings\"][\"internal_gain\"],d[\"settings\"][\"dark_white\"]')\" = '3.5 True' ]"
check "gain 20 is clamped to 8" "[ \"\$(curl -s -XPOST -d '{\"internal_gain\":20}' $S | js 'd[\"settings\"][\"internal_gain\"]')\" = '8' ]"
kill $SIMPID; sleep 0.5
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
check "kept after a restart" "[ \"\$(curl -s $S | js 'd[\"settings\"][\"internal_gain\"],d[\"settings\"][\"dark_white\"]')\" = '8 True' ]"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
