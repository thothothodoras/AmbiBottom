#!/bin/bash
# v0.69: hue_table over the strip API (36 numbers, clamped), kept in a colour slot and given back on load.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18535; SPORT=21945; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip; W=$H/ambi/api/settings/wb_slots
check "default table: 36 numbers, node 240° = -8 / 1.15 / 1" "[ \"\$(curl -s $S | js 'len(d[\"settings\"][\"hue_table\"]),d[\"settings\"][\"hue_table\"][24:27]')\" = '36 [-8, 1.15, 1]' ]"
TAB=$(python3 -c "t=[0,1,1]*12; t[24:27]=[-8,1.15,0.7]; t[2]=9; print(t)")
check "set a table (level 0.7 at 240°; 9 clamped to 2)" "[ \"\$(curl -s -XPOST -d '{\"hue_table\":$TAB}' $S | js 'd[\"settings\"][\"hue_table\"][26],d[\"settings\"][\"hue_table\"][2]')\" = '0.7 2' ]"
curl -s -XPOST -d '{"slot":3,"action":"save","name":"t"}' $W > /dev/null
curl -s -XPOST -d "{\"hue_table\":$(python3 -c 'print([0,1,1]*12)')}" $S > /dev/null
check "loading the slot gives its table back, not «modified»" "curl -s -XPOST -d '{\"slot\":3,\"action\":\"load\"}' $W > /dev/null; [ \"\$(curl -s $S | js 'd[\"settings\"][\"hue_table\"][26]')\" = 0.7 ] && [ \"\$(curl -s $W | js 'd.get(\"modified\")')\" = False ]"
check "a wrong table (3 numbers) is refused" "[ \$(curl -s -o /dev/null -w '%{http_code}' -XPOST -d '{\"hue_table\":[1,2,3]}' $S) = 422 ] || [ \"\$(curl -s $S | js 'len(d[\"settings\"][\"hue_table\"])')\" = 36 ]"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
