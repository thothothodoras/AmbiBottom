#!/bin/bash
# v0.62: the TV's «black» Hue value -> black_mode tv / off / colour (+ black_r/g/b) in the strip settings, and the
# two fields on the ESP page (headless). The rendering itself is in tests/test_shared_pipeline.cpp. Loopback only.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18510; SPORT=21920; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$2" "$1"; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 1
S=$H/ambi/api/settings/strip
check "default: black_mode tv, black 13 / 17 / 27 (v0.61 behaviour kept)" "[ \"\$(curl -s $S | js 'd[\"settings\"][\"black_mode\"],d[\"settings\"][\"black_r\"],d[\"settings\"][\"black_g\"],d[\"settings\"][\"black_b\"]')\" = 'tv 13 17 27' ]"
check "save colour 6 / 5 / 9 -> read back" "[ \$(code $S '{\"black_mode\":\"colour\",\"black_r\":6,\"black_g\":5,\"black_b\":9}') = 200 ] && [ \"\$(curl -s $S | js 'd[\"settings\"][\"black_mode\"],d[\"settings\"][\"black_r\"],d[\"settings\"][\"black_g\"],d[\"settings\"][\"black_b\"]')\" = 'colour 6 5 9' ]"
check "out of range is clamped like every strip setting (black_r 300 -> 255), an unknown mode keeps the old one" "[ \$(code $S '{\"black_r\":300,\"black_mode\":\"dark\"}') = 200 ] && [ \"\$(curl -s $S | js 'd[\"settings\"][\"black_mode\"],d[\"settings\"][\"black_r\"]')\" = 'colour 255' ] && curl -s -XPOST -d '{\"black_r\":6}' $S > /dev/null"
check "the slot / Linux validation (settings::validate_json) refuses them" "[ \$(curl -s -o /dev/null -w '%{http_code}' -XPOST -d '{\"slot\":1,\"action\":\"save\",\"name\":\"x\",\"values\":{\"black_r\":300}}' $H/ambi/api/settings/wb_slots) != 200 ]"
check "off is accepted" "[ \$(code $S '{\"black_mode\":\"off\"}') = 200 ] && [ \"\$(curl -s $S | js 'd[\"settings\"][\"black_mode\"]')\" = 'off' ]"
check "kept after a restart of the simulator (saved)" "kill $SIMPID; wait $SIMPID 2>/dev/null; \"$SIM\" \"$D/state\" $HP $SPORT 3 >> \"$D/sim.log\" 2>&1 & SIMPID=\$!; sleep 1; [ \"\$(curl -s $S | js 'd[\"settings\"][\"black_mode\"],d[\"settings\"][\"black_r\"]')\" = 'off 6' ]"
CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ -x "$CHROME" ] && [ -d "$NODE_PATH/playwright" ]; then
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const b = await chromium.launch({ executablePath: process.env.CHROME }); const p = await b.newPage(); const errs = [];
  p.on('pageerror', e => errs.push(String(e)));
  await p.goto(process.env.SIM_URL + '/ambi/el'); await p.waitForTimeout(3000);
  const r = await p.evaluate(() => ({ mode: document.getElementById('setBlackMode') && document.getElementById('setBlackMode').value,
    r: document.getElementById('setBlackR') && document.getElementById('setBlackR').value,
    label: (document.querySelector('label[for=setBlackMode]') || {}).textContent }));
  console.log(JSON.stringify({ ...r, errs })); await b.close();
})();
JS
  out=$(CHROME="$CHROME" NODE_PATH="$NODE_PATH" SIM_URL=$H timeout 60 node "$D/p.js" 2>&1)
  check "ESP page (el): the fields show the saved off / 6, Greek label, no errors ($out)" "echo '$out' | python3 -c \"import json,sys;d=json.load(sys.stdin);sys.exit(0 if d['mode']=='off' and d['r']=='6' and 'μαύρη' in d['label'] and not d['errs'] else 1)\""
else echo "[skip] headless Chromium"; fi
kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
