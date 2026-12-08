#!/bin/bash
# v0.53: the memory slots also keep the calibration's colour matrix (cm_on + cm): save (what is in
# force, or given "values"), load (applies it; an older slot = cm_on false), copy between slots;
# against the simulator (build/esp_app_sim). Loopback only.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18505; SPORT=21915; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip; W=$S/../wb_slots; W=$H/ambi/api/settings/wb_slots
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$1" $W; }
slots() { curl -s $W | js "$1"; }
CM='[0.8418,0.1854,0.0499,0.0086,0.3453,0.017,-0.0152,-0.0583,0.3454]'
curl -s -XPOST -d '{"wb_r":1,"wb_g":0.38,"wb_b":0.22,"brightness":0.6,"wb_keep_pure":false}' $S > /dev/null
curl -s -XPOST -d '{"slot":1,"action":"save","name":"Τωρινό"}' $W > /dev/null
check "save (no values): the white balance in force, cm_on false" "[ \"\$(slots 'd[\"slots\"][0][\"name\"],d[\"slots\"][0][\"wb\"],d[\"slots\"][0][\"cm_on\"]')\" = 'Τωρινό [1, 0.38, 0.22] False' ]"
curl -s -XPOST -d "{\"slot\":2,\"action\":\"save\",\"name\":\"Βαθμονόμηση\",\"values\":{\"cm_on\":true,\"cm\":$CM}}" $W > /dev/null
check "save with values: slot 2 keeps the matrix, the strip is NOT changed" "[ \"\$(slots 'd[\"slots\"][1][\"cm_on\"],d[\"slots\"][1][\"cm\"][0],d[\"slots\"][1][\"cm\"][4]')\" = 'True 0.8418 0.3453' ] && [ \"\$(curl -s $S | js 'd[\"settings\"][\"cm_on\"]')\" = False ]"
check "save with bad values: 422 values" "[ \$(code '{\"slot\":2,\"action\":\"save\",\"values\":{\"cm\":[1,2]}}') = 422 ] && [ \$(code '{\"slot\":2,\"action\":\"save\",\"values\":5}') = 422 ]"
curl -s -XPOST -d '{"slot":2,"action":"load"}' $W > /dev/null
check "load slot 2: the matrix is in force and saved" "[ \"\$(curl -s $S | js 'd[\"settings\"][\"cm_on\"],d[\"settings\"][\"cm\"][4],d[\"preview\"]')\" = 'True 0.3453 False' ]"
curl -s -XPOST -d '{"slot":1,"action":"load"}' $W > /dev/null
check "load slot 1: back to the plain white balance (cm_on false)" "[ \"\$(curl -s $S | js 'd[\"settings\"][\"cm_on\"],d[\"settings\"][\"wb_g\"]')\" = 'False 0.38' ]"
curl -s -XPOST -d '{"slot":2,"action":"load"}' $W > /dev/null
check "copy: slot 2 -> slot 3, name and matrix" "curl -s -XPOST -d '{\"slot\":3,\"action\":\"copy\",\"from\":2}' $W > /dev/null && [ \"\$(slots 'd[\"slots\"][2][\"name\"],d[\"slots\"][2][\"cm_on\"],d[\"slots\"][2][\"cm\"][8]')\" = 'Βαθμονόμηση True 0.3454' ]"
check "copy: from must be another slot 1..3 (422), an empty one 422" "[ \$(code '{\"slot\":3,\"action\":\"copy\",\"from\":3}') = 422 ] && [ \$(code '{\"slot\":3,\"action\":\"copy\",\"from\":7}') = 422 ] && curl -s -XPOST -d '{\"slot\":1,\"action\":\"clear\"}' $W >/dev/null && [ \$(code '{\"slot\":3,\"action\":\"copy\",\"from\":1}') = 422 ]"
kill $SIMPID; wait $SIMPID 2>/dev/null
# an older slot (v0.50-v0.52: no cm) in slot 1, written the way those versions did
printf '%s' '{"name":"dnb","wb":[1,0.33,0.266],"keep_pure":false}' > "$D/state/wb_slot1.nvs"
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
check "slots and the loaded matrix survive a restart" "[ \"\$(slots 'd[\"slots\"][2][\"cm_on\"]')\" = True ] && [ \"\$(curl -s $S | js 'd[\"settings\"][\"cm_on\"]')\" = True ]"
check "an older slot without a matrix: shown cm_on false, loads with the matrix OFF" "[ \"\$(slots 'd[\"slots\"][0][\"name\"],d[\"slots\"][0][\"cm_on\"]')\" = 'dnb False' ] && curl -s -XPOST -d '{\"slot\":1,\"action\":\"load\"}' $W > /dev/null && [ \"\$(curl -s $S | js 'd[\"settings\"][\"cm_on\"],d[\"settings\"][\"wb_g\"]')\" = 'False 0.33' ]"
P="$R/firmware/wled-usermod/AmbiBottom/ambi_page_el.html"
check "page: slot hint + «διόρθωση χρώματος ✦» mark (v0.55: the eye sliders work on a matrix too)" "grep -q 'διόρθωση χρώματος ✦ ή ισορροπία λευκού' $P && grep -q \"s.cm_on?'διόρθωση χρώματος ✦'\" $P"
kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
