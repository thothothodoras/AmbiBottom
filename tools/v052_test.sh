#!/bin/bash
# v0.52: the companion's firmware side - the calibration's colour matrix (cm / cm_on in the strip
# settings, also as a preview, never saved by it), «hold a test colour» (POST /ambi/api/test_colour,
# the current budget still holds), «Ποιος ρωτάει» (GET /ambi/api/discovery) and the page's panel -
# against the simulator (build/esp_app_sim). Loopback only.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18504; SPORT=21914; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip
NVS="$D/state/strip.nvs"
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$2" "$1"; }
get() { curl -s $S | js "$1"; }

# ---- colour matrix in the strip settings
check "defaults: cm_on false, cm = identity" "[ \"\$(get 'd[\"settings\"][\"cm_on\"],d[\"settings\"][\"cm\"]')\" = 'False [1, 0, 0, 0, 1, 0, 0, 0, 1]' ]"
curl -s -XPOST -d '{"wb_r":1,"wb_g":0.38,"wb_b":0.22,"brightness":0.6}' $S > /dev/null
cp "$NVS" "$D/before.nvs"
check "preview with cm_on + cm: 200, in force, not saved" "[ \$(code $S '{\"preview\":true,\"cm_on\":true,\"cm\":[0.9,0.1,0,0,1.2,0,0,0.05,1.4]}') = 200 ] && [ \"\$(get 'd[\"preview\"],d[\"settings\"][\"cm_on\"],d[\"settings\"][\"cm\"][4]')\" = 'True True 1.2' ] && cmp -s $NVS $D/before.nvs"
check "GET saved: cm_on false + the identity while the preview runs" "[ \"\$(get 'd[\"saved\"][\"cm_on\"],d[\"saved\"][\"cm\"][4]')\" = 'False 1' ]"
check "preview: cm must be 9 numbers (422), cm_on a bool (422)" "[ \$(code $S '{\"preview\":true,\"cm\":[1,2,3]}') = 422 ] && [ \$(code $S '{\"preview\":true,\"cm_on\":1}') = 422 ]"
curl -s -XPOST -d '{"rise_ms":150}' $S > /dev/null
check "another normal change ends the preview from the SAVED matrix (cm_on false)" "[ \"\$(get 'd[\"preview\"],d[\"settings\"][\"cm_on\"],d[\"settings\"][\"cm\"][4]')\" = 'False False 1' ]"
curl -s -XPOST -d '{"cm_on":true,"cm":[0.9,0.1,0,0,1.2,0,0,0.05,9]}' $S > /dev/null
check "a normal POST saves cm (clamped to -2..2)" "[ \"\$(get 'd[\"settings\"][\"cm_on\"],d[\"settings\"][\"cm\"][8]')\" = 'True 2' ] && grep -q '\"cm_on\":true' $NVS"
kill $SIMPID; wait $SIMPID 2>/dev/null
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
check "cm survives a restart" "[ \"\$(get 'd[\"settings\"][\"cm_on\"],d[\"settings\"][\"cm\"][4]')\" = 'True 1.2' ]"

# ---- hold a test colour
TC=$H/ambi/api/test_colour
check "test colour: 200 with the colour, not scaled, 30 s by default" "[ \"\$(curl -s -XPOST -d '{\"r\":0,\"g\":96,\"b\":0}' $TC | js 'd[\"rgb\"],d[\"scaled\"],d[\"ms\"]')\" = '[0, 96, 0] False 30000' ]"
check "test colour: rgb 0..255 whole numbers, ms 500..60000 (422)" "[ \$(code $TC '{\"r\":300,\"g\":0,\"b\":0}') = 422 ] && [ \$(code $TC '{\"r\":1.5,\"g\":0,\"b\":0}') = 422 ] && [ \$(code $TC '{\"g\":1,\"b\":0}') = 422 ] && [ \$(code $TC '{\"r\":1,\"g\":0,\"b\":0,\"ms\":100}') = 422 ] && [ \$(code $TC 'x') = 400 ]"
check "test colour: off" "curl -s -XPOST -d '{\"off\":true}' $TC | grep -q '\"off\":true'"
curl -s -XPOST -d '{"current_budget_ma":300}' $S > /dev/null
check "test colour: full white over the budget is scaled down as a whole" "[ \"\$(curl -s -XPOST -d '{\"r\":255,\"g\":255,\"b\":255,\"ms\":5000}' $TC | js 'd[\"scaled\"], d[\"rgb\"][0]==d[\"rgb\"][1]==d[\"rgb\"][2], d[\"rgb\"][0]<255')\" = 'True True True' ]"

# ---- who is asking
curl -s "$H/sim/ssdp?st=urn:schemas-upnp-org:device:basic:1" > /dev/null
curl -s "$H/sim/ssdp?st=urn:dial-multiscreen-org:service:dial:1" > /dev/null
curl -s "$H/sim/ssdp?st=urn:schemas-upnp-org:device:basic:1" > /dev/null
DI=$(curl -s $H/ambi/api/discovery)
check "discovery: the Linux page's shape, no switch (can_edit false, hue_only true)" "echo '$DI' | js 'd[\"available\"],d[\"can_edit\"],d[\"hue_only\"],len(d[\"askers\"])' | grep -qx 'True False True 2'"
check "discovery: the Hue search answered (2x), the cast search ignored" "echo '$DI' | js '[(a[\"what\"][:22],a[\"count\"],a[\"answered\"],a[\"hue_search\"]) for a in d[\"askers\"]]' | grep -q \"('urn:schemas-upnp-org:d', 2, True, True), ('urn:dial-multiscreen-o', 1, False, False)\""

# ---- the page
P="$D/el.html"; cp "$R/firmware/wled-usermod/AmbiBottom/ambi_page_el.html" "$P"
check "page: «Ποιος ρωτάει» is on the ESP's Bridge tab (panel + index), without the Linux switch" "grep -q 'id=\"discoveryPanel\"' $P && grep -q 'data-goto=\"discoveryPanel\"' $P && ! grep -q 'discHueOnly\" disabled' $P && ! grep -q 'async function loadDiscovery(){return;' $P"
check "page (English): the panel is translated" "grep -q '>Who is asking<' $R/firmware/wled-usermod/AmbiBottom/ambi_page.html"

kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
