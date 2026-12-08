#!/bin/bash
# v0.61: + cast / mode in the mailbox, the camera thumbnail, three results; and a headless run of the
# companion (measure.html) + the ESP page together on the simulator (tools/headless/r61.js). Loopback only.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18509; SPORT=21919; WP=18780; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$2" "$1"; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
python3 -m http.server $WP --bind 127.0.0.1 --directory "$R/companion" > "$D/http.log" 2>&1 & WPID=$!
sleep 1
C=$H/ambi/api/companion
check "mailbox: try / untry / keep accepted; keep needs slot 1..3 (422), the slot comes back as arg" "[ \$(code $C '{\"cmd\":\"try\"}') = 200 ] && [ \$(code $C '{\"cmd\":\"untry\"}') = 200 ] && [ \$(code $C '{\"cmd\":\"keep\"}') = 422 ] && [ \$(code $C '{\"cmd\":\"keep\",\"slot\":4}') = 422 ] && [ \"\$(curl -s -XPOST -d '{\"cmd\":\"keep\",\"slot\":3}' $C | js 'd[\"cmd\"],d[\"arg\"]')\" = 'keep 3' ]"
check "mailbox: an unknown command still 422" "[ \$(code $C '{\"cmd\":\"reboot\"}') = 422 ]"
check "mailbox v0.61: cast needs a known «what» (red ok, «quick» / none / «x» 422); start takes quick / full only" "[ \"\$(curl -s -XPOST -d '{\"cmd\":\"cast\",\"what\":\"red\"}' $C | js 'd[\"cmd\"],d[\"what\"]')\" = 'cast red' ] && [ \$(code $C '{\"cmd\":\"cast\",\"what\":\"quick\"}') = 422 ] && [ \$(code $C '{\"cmd\":\"cast\"}') = 422 ] && [ \$(code $C '{\"cmd\":\"cast\",\"what\":\"x\"}') = 422 ] && [ \$(code $C '{\"cmd\":\"start\",\"what\":\"full\"}') = 200 ] && [ \$(code $C '{\"cmd\":\"start\",\"what\":\"red\"}') = 422 ]"
curl -s -XPOST -d '{"wb_r":1,"wb_g":0.38,"wb_b":0.22,"brightness":0.6}' $H/ambi/api/settings/strip > /dev/null
CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ -x "$CHROME" ] && [ -d "$NODE_PATH/playwright" ]; then
  CHROME="$CHROME" NODE_PATH="$NODE_PATH" SIM_URL=$H PAGE_URL=http://127.0.0.1:$WP/measure.html SHOT="${SHOT:-}" \
    timeout 150 node "$T/headless/r61.js" > "$D/r60.txt" 2>&1
  while IFS= read -r l; do case "$l" in "[ok] "*) ok "browser: ${l#\[ok\] }";; "[FAIL] "*) bad "browser: ${l#\[FAIL\] }";; ERR*) bad "browser: $l";; esac; done < "$D/r60.txt"
  grep -q '^PASS$' "$D/r60.txt" || { [ -s "$D/r60.txt" ] || bad "browser: no output"; }
else echo "[skip] headless Chromium (no $CHROME or playwright)"; fi
kill $SIMPID $WPID 2>/dev/null; wait $SIMPID $WPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
