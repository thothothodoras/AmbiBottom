#!/bin/bash
# v0.63: capture replies in pages of ≤ 40 rows ("more"), the tvtest tool reads them all; the ESP page keeps the
# quick / full choice and turns the camera picture. (The try / catch for failed allocations only runs on the ESP.)
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18512; SPORT=21922; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
[ -x "$T/sender" ] || { echo "no $T/sender"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
curl -s -XPOST -d '{"action":"start"}' $H/ambi/api/service > /dev/null
curl -s -XPOST $H/sim/press > /dev/null
RESP=$(curl -s -XPOST $H/api -d '{"devicetype":"v063#test","generateclientkey":true}')
U=$(echo "$RESP" | js 'd[0]["success"]["username"]'); K=$(echo "$RESP" | js 'd[0]["success"]["clientkey"]')
G=$(curl -s -XPOST $H/api/$U/groups -d '{"lights":["1","2","3"],"type":"Entertainment","class":"TV"}' | js 'd[0]["success"]["id"]')
curl -s -XPOST -d '{"on":true}' $H/ambi/api/capture > /dev/null
curl -s -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}' > /dev/null
SENDER_HOST=127.0.0.1 SENDER_LAMPS=3 "$T/sender" "$U" "$K" $SPORT 8 > "$D/sender.log" 2>&1 & SP=$!
sleep 6
R0=$(curl -s "$H/ambi/api/capture?from=0")
check "capture from 0 after ~5 s of frames: 40 rows, more:true, next = the 40th seq, reply < 7 KB (${#R0} B)" "[ \"\$(echo '$R0' | js 'len(d[\"rows\"]),d[\"more\"],d[\"next\"]==d[\"rows\"][-1][0]')\" = '40 True True' ] && [ ${#R0} -lt 7000 ]"
N=$(echo "$R0" | js 'd["next"]'); ALL=40; MORE=True; PAGES=1
while [ "$MORE" = True ] && [ $PAGES -lt 10 ]; do P=$(curl -s "$H/ambi/api/capture?from=$N"); ALL=$((ALL+$(echo "$P" | js 'len(d["rows"])'))); MORE=$(echo "$P" | js 'd["more"]'); N=$(echo "$P" | js 'd["next"]'); PAGES=$((PAGES+1)); done
check "paging with ?from=next reaches the newest row (more:false) - $PAGES pages, $ALL rows (the ring keeps 128)" "[ \"$MORE\" = False ] && [ $ALL -ge 100 ] && [ $ALL -le 140 ]"
check "nothing new: rows [], more:false, next unchanged" "[ \"\$(curl -s \"$H/ambi/api/capture?from=999999\" | js 'len(d[\"rows\"]),d[\"more\"]')\" = '0 False' ]"
wait $SP 2>/dev/null
# the tvtest tool against the simulator: no TV, no catt - only the reading loop (the paging) is exercised
cat > "$D/t.py" <<'PY'
import sys, json, urllib.request
sys.path.insert(0, sys.argv[1]); import tvtest_bt as t
base = sys.argv[2]
n, rows = 0, 0
for _ in range(6):
    c = t.http(base + f"/capture?from={n}")
    rows += len(c["rows"]); n = c["next"]
    if not c.get("more"): break
print(rows)
PY
check "tvtest_bt.http pages through the replies (selftest PASS too)" "[ \$(python3 '$D/t.py' '$T' $H/ambi/api) -ge 100 ] && python3 '$T/tvtest_bt.py' selftest | grep -q '^PASS'"
CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ -x "$CHROME" ] && [ -d "$NODE_PATH/playwright" ]; then
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
const SIM = process.env.SIM_URL, out = [];
const ok = (n, c) => out.push((c ? '[ok] ' : '[FAIL] ') + n);
(async () => {
  const b = await chromium.launch({ executablePath: process.env.CHROME }); const p = await b.newPage(); const errs = [];
  p.on('pageerror', e => errs.push(String(e)));
  // a phone that says «quick», with a camera picture
  const post = (body) => fetch(SIM + '/ambi/api/companion', { method: 'POST', body: JSON.stringify(body) });
  const tick = () => post({ status: { state: 'lock', running: false, progress: 0, locked: false, mode: 'quick', cast: true, hidden: false }, ack: 0 });
  await tick();
  const jpg = Buffer.from('/9j/4AAQSkZJRgABAQEASABIAAD/2wBDAP//////////////////////////////////////////////////////////////////////////////////////wgALCAABAAEBAREA/8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQABPxA=', 'base64');
  await fetch(SIM + '/ambi/api/companion/cam', { method: 'POST', body: jpg });
  const tm = setInterval(tick, 800);
  await p.goto(SIM + '/ambi/el'); await p.waitForTimeout(2500);
  await p.evaluate(() => { const t = document.getElementById('tabBridge'); if (t) t.click(); document.getElementById('espCamPanel').scrollIntoView(); });
  await p.waitForTimeout(2600);
  await p.evaluate(() => { const s = document.getElementById('remMode'); s.disabled = false; s.value = 'full'; s.dispatchEvent(new Event('change')); document.body.focus(); });
  await p.waitForTimeout(3500);
  ok('the «Πλήρης» choice stays while the phone still says quick (was: jumped back)', await p.evaluate(() => document.getElementById('remMode').value === 'full'));
  ok('camera picture shown with a ↻ button', await p.evaluate(() => !document.getElementById('remCamWrap').hidden && !!document.getElementById('remCamRot')));
  await p.click('#remCamRot');
  ok('↻ turns it 90° and remembers it', await p.evaluate(() => /rotate\(90deg\)/.test(document.getElementById('remCam').style.transform) && localStorage.getItem('ambiCamRot') === '90'));
  await p.reload(); await p.waitForTimeout(3000);
  ok('after a reload still 90°', await p.evaluate(() => /rotate\(90deg\)/.test(document.getElementById('remCam').style.transform)));
  clearInterval(tm);
  ok('no page errors: ' + errs.join(' | ').slice(0, 200), errs.length === 0);
  await b.close(); console.log(out.join('\n'));
})().catch(e => { console.log(out.join('\n')); console.log('ERR ' + e); });
JS
  CHROME="$CHROME" NODE_PATH="$NODE_PATH" SIM_URL=$H timeout 90 node "$D/p.js" > "$D/p.txt" 2>&1
  while IFS= read -r l; do case "$l" in "[ok] "*) ok "browser: ${l#\[ok\] }";; "[FAIL] "*) bad "browser: ${l#\[FAIL\] }";; ERR*) bad "browser: $l";; esac; done < "$D/p.txt"
else echo "[skip] headless Chromium"; fi
kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
