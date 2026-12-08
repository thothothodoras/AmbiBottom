#!/bin/bash
# v0.68: hue_fix over the strip API; colour slots carry the internal colours (hue_internal, internal_gain,
# dark_white, hue_fix) and an OLDER slot (without them) loads with them off.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18534; SPORT=21944; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip; W=$H/ambi/api/settings/wb_slots
check "hue_fix default off, settable" "[ \"\$(curl -s $S | js 'd[\"settings\"][\"hue_fix\"]')\" = False ] && [ \"\$(curl -s -XPOST -d '{\"hue_fix\":true}' $S | js 'd[\"settings\"][\"hue_fix\"]')\" = True ]"
curl -s -XPOST -d '{"hue_internal":true,"internal_gain":3,"dark_white":true,"hue_fix":true}' $S > /dev/null
check "save slot 1: it carries hue_internal / gain / dark_white / hue_fix" "[ \"\$(curl -s -XPOST -d '{\"slot\":1,\"action\":\"save\",\"name\":\"internal\"}' $W | js 'd[\"slots\"][0][\"hue_internal\"],d[\"slots\"][0][\"internal_gain\"],d[\"slots\"][0][\"dark_white\"],d[\"slots\"][0][\"hue_fix\"]')\" = 'True 3 True True' ]"
# an older slot (v0.55 layout, no internal fields) written straight into the sim's store
python3 - "$D/state" <<'PY'
import sys, os, json, glob
d = sys.argv[1]
old = {"name": "old", "wb": [1, 0.38, 0.22], "keep_pure": False, "cm_on": True, "cm": [0.7, 0.1, 0, 0, 0.33, 0.07, 0, 0, 0.34],
       "brightness": 0.65, "trim_warm": -1, "trim_green": 0, "saturation": 1.6}
open(os.path.join(d, "wb_slot2.nvs"), "w").write(json.dumps(old))
PY
check "the older slot lists the internal fields as null" "[ \"\$(curl -s $W | js 'd[\"slots\"][1][\"name\"],d[\"slots\"][1][\"hue_internal\"]')\" = 'old None' ]"
check "loading the older slot turns the internal colours off (gain 1)" "curl -s -XPOST -d '{\"slot\":2,\"action\":\"load\"}' $W > /dev/null; [ \"\$(curl -s $S | js 'd[\"settings\"][\"hue_internal\"],d[\"settings\"][\"internal_gain\"],d[\"settings\"][\"dark_white\"],d[\"settings\"][\"hue_fix\"]')\" = 'False 1 False False' ]"
check "loading slot 1 brings them back, and it is not «modified»" "curl -s -XPOST -d '{\"slot\":1,\"action\":\"load\"}' $W > /dev/null; [ \"\$(curl -s $S | js 'd[\"settings\"][\"hue_internal\"],d[\"settings\"][\"internal_gain\"]')\" = 'True 3' ] && [ \"\$(curl -s $W | js 'd.get(\"modified\")')\" = False ]"
check "changing the gain marks the slot «modified»" "curl -s -XPOST -d '{\"internal_gain\":4}' $S > /dev/null; [ \"\$(curl -s $W | js 'd.get(\"modified\")')\" = True ]"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
