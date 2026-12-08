#!/bin/bash
# v0.66: the dither / LED-black settings over the strip API, and on the strip: a TV-black frame with black_mode
# «led» gives black_led_* averaged over the LEDs; dither keeps a dim frame's average and stays static.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18532; SPORT=21942; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip
check "defaults: dither off, black_led 1.4 / 1 / 0.85" "[ \"\$(curl -s $S | js 'd[\"settings\"][\"dither\"],d[\"settings\"][\"black_led_r\"],d[\"settings\"][\"black_led_g\"],d[\"settings\"][\"black_led_b\"]')\" = 'False 1.4 1 0.85' ]"
check "set dither + black_mode led + black_led 1.2 / 0.9 / 0.7" "[ \"\$(curl -s -XPOST -d '{\"dither\":true,\"black_mode\":\"led\",\"black_led_r\":1.2,\"black_led_g\":0.9,\"black_led_b\":0.7}' $S | js 'd[\"settings\"][\"dither\"],d[\"settings\"][\"black_mode\"],d[\"settings\"][\"black_led_b\"]')\" = 'True led 0.7' ]"
check "black_led_r 20 is clamped to 16 (the ESP strip POST clamps, as for black_r)" "[ \"\$(curl -s -XPOST -d '{\"black_led_r\":20}' $S | js 'd[\"settings\"][\"black_led_r\"]')\" = '16' ]"
check "kept after a restart of the sim (saved)" "kill $SIMPID; sleep 0.5; ('$SIM' '$D/state' $HP $SPORT 3 >> '$D/sim.log' 2>&1 &); sleep 0.8; [ \"\$(curl -s $S | js 'd[\"settings\"][\"dither\"],d[\"settings\"][\"black_mode\"]')\" = 'True led' ]"
for p in $(ps -eo pid,args | awk -v hp=$HP '$2 ~ /esp_app_sim$/ && $0 ~ hp {print $1}'); do kill $p 2>/dev/null; done
rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
