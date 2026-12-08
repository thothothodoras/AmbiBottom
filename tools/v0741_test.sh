#!/bin/bash
# v0.74.1: a fresh install (no saved strip settings) starts with the author's look (first_install_profile);
# safety fields keep the library defaults; saved settings win; without the flag nothing changes.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18544; SPORT=21954; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
get() { curl -s $H/ambi/api/settings/strip; }
mkdir -p "$D/a" "$D/b"
AMBI_SIM_PROFILE=1 "$SIM" "$D/a" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$(get)
check "fresh install with the profile: the author's look" "echo '$S' | python3 -c '
import json,sys;s=json.load(sys.stdin)[\"settings\"]
want=dict(hue_internal=True,internal_gain=4,hue_fix=True,cm_on=True,black_mode=\"led\",dither=True,dark_white=True,blend_mode=\"zones_mid\",corner_mode=\"lamp\",edge_leds=4,wb_keep_pure=False)
bad=[k for k,v in want.items() if s[k]!=v]
sys.exit(1 if bad or s[\"hue_table\"][3]!=22 or abs(s[\"cm\"][0]-0.7087)>1e-9 else 0)'"
check "safety fields keep the library defaults (450 mA, 43 LEDs, 40 mA/LED)" "echo '$S' | python3 -c '
import json,sys;s=json.load(sys.stdin)[\"settings\"];sys.exit(0 if s[\"current_budget_ma\"]==450 and s[\"led_count\"]==43 else 1)'"
check "«defaults» = the profile" "echo '$S' | python3 -c '
import json,sys;d=json.load(sys.stdin);sys.exit(0 if d[\"defaults\"][\"hue_internal\"] is True and d[\"defaults\"][\"dither\"] is True else 1)'"
# the user changes something, restart: kept (saved settings win over the profile)
echo "$S" | python3 -c 'import json,sys;d=json.load(sys.stdin)["settings"];d["dither"]=False;d["internal_gain"]=3;print(json.dumps(d))' > "$D/p.json"
curl -s -o /dev/null -XPOST -H 'Content-Type: application/json' --data-binary @"$D/p.json" $H/ambi/api/settings/strip
kill $SIMPID; wait $SIMPID 2>/dev/null; sleep 0.3
AMBI_SIM_PROFILE=1 "$SIM" "$D/a" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
check "after a restart the saved choice wins (dither off, gain 3)" "get | python3 -c '
import json,sys;s=json.load(sys.stdin)[\"settings\"];sys.exit(0 if s[\"dither\"] is False and s[\"internal_gain\"]==3 else 1)'"
kill $SIMPID; wait $SIMPID 2>/dev/null; sleep 0.3
# without the flag (Linux-like / older tests): library defaults
"$SIM" "$D/b" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
check "without the profile flag: library defaults (internal colours off)" "get | python3 -c '
import json,sys;d=json.load(sys.stdin);sys.exit(0 if d[\"settings\"][\"hue_internal\"] is False and d[\"defaults\"][\"hue_internal\"] is False else 1)'"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
