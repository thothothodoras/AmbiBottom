#!/bin/bash
# v0.75 (page redesign): one health chip, RAM chip, connection popover with recent events, one bottom view
# selector, map settings behind the cog, lamp rows in the drawer (channel count = lamps), the last picture
# hatched when the stream stops, grouped Bridge index, folded tools (nothing polled while folded),
# toasts, the unsaved-changes bar and switches for the Yes / No lists. Headless Chrome against the simulator with a 5-lamp sender.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18575; SPORT=21975; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
P=$R/firmware/wled-usermod/AmbiBottom/ambi_page.html
check "page files up to date (built from page/ambi_page.src.html)" "python3 $T/make_esp_page.py --check > /dev/null && grep -q 'page/ambi_page.src.html' $R/firmware/wled-usermod/AmbiBottom/ambi_page_gz.h"
check "page: no Greek left in the English page (except the EL language link)" "python3 -c \"import re,sys;s=open('$P',encoding='utf-8').read().replace('Ελληνικά','').replace('ΕΛ','');sys.exit(1 if re.search('[\\u0370-\\u03ff]',s) else 0)\""
check "page: one bottom selector, no 'leds' views, no sides selector" "! grep -q 'data-bottom=\"leds\"' $P && ! grep -q 'data-side=' $P"
check "page: no Linux-only login / identity / SSE code" "! grep -q 'loginDialog\|identityList\|EventSource' $P"
check "page budget: < 70000 B gz" "[ \$(grep -o 'AMBI_PAGE_GZ_LEN = [0-9]*\|AMBI_PAGE_GZ_LEN [0-9]*' $R/firmware/wled-usermod/AmbiBottom/ambi_page_gz.h | grep -o '[0-9]*\$') -lt 70000 ]"
CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ ! -x "$CHROME" ] || [ ! -d "$NODE_PATH/playwright" ] || [ ! -x "$R/tools/sender" ]; then
  echo "(no headless Chrome or sender: browser checks skipped)"
else
  mkdir -p "$D/state"
  "$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
  for i in $(seq 1 30); do curl -s -o /dev/null $H/ambi && break; sleep 0.2; done
  curl -s -XPOST -d '{"action":"start"}' $H/ambi/api/service > /dev/null
  curl -s -XPOST $H/sim/press > /dev/null
  RESP=$(curl -s -XPOST $H/api -d '{"devicetype":"v075#test","generateclientkey":true}')
  U=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["username"])'); K=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["clientkey"])')
  G=$(curl -s -XPOST $H/api/$U/groups -d '{"lights":["1","2","3","4","5"],"type":"Entertainment","class":"TV"}' | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["id"])')
  curl -s -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}' > /dev/null
  SENDER_HOST=127.0.0.1 SENDER_LAMPS=5 "$R/tools/sender" "$U" "$K" $SPORT 9 > "$D/snd" 2>&1 & SND=$!
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const b = await chromium.launch({ executablePath: process.env.CHROME }); const errs = [];
  const p = await b.newPage({ viewport: { width: 1440, height: 900 } });
  p.on('pageerror', e => errs.push(String(e)));
  await p.addInitScript(() => { try { localStorage.clear(); } catch (e) {} });
  await p.goto(process.env.SIM_URL + '/ambi#live'); await p.waitForTimeout(3000);
  const r = { errs };
  const t = s => p.evaluate(s => (document.querySelector(s) || {}).textContent || '', s);
  r.health = await t('#healthText'); r.healthState = await p.$eval('#inputsToggle', e => e.dataset.health || '');
  r.ram = await p.$eval('#ramChip', e => !e.hidden);
  r.bottomOpts = await p.$$eval('[data-bottom]', a => a.map(e => e.dataset.bottom).join(','));
  await p.click('#inputsToggle'); await p.waitForTimeout(800);
  r.events = await p.$$eval('#popEvents li', a => a.length);
  await p.keyboard.press('Escape'); await p.waitForTimeout(200);
  await p.click('#mapCog'); r.cog = await p.$eval('#mapPop', e => !e.hidden);
  await p.mouse.click(5, 5); r.cogClosed = await p.$eval('#mapPop', e => e.hidden);
  await p.click('#virtualLampsButton'); await p.waitForTimeout(500);
  r.drawerChannels = await t('#drawerChannels'); r.lampRows = await p.$$eval('.lamp-row', a => a.length);
  await p.keyboard.press('Escape'); await p.waitForTimeout(300);
  await p.waitForTimeout(12000);   /* the sender stopped: the last picture stays, hatched */
  r.staleTag = await p.$eval('#staleHue', e => e.hidden ? '' : e.textContent);
  r.staleEdge = await p.$$eval('.edge.stale', a => a.length);
  await p.evaluate(() => window.ambiGoto('techPanel')); await p.waitForTimeout(600);
  r.gotoBridge = await p.$eval('#paneBridge', e => !e.hidden); r.toolsOpen = await p.$eval('#grpTools', e => e.open);
  r.address = await p.evaluate(() => location.hash);
  r.yn = await p.$$eval('#stripForm .yn input', a => a.length);
  r.ynSync = await p.evaluate(() => { const s = document.getElementById('setRgbw'), c = document.getElementById('setRgbwSw');
    s.value = 'true'; const a = c.checked; s.value = 'false'; return a && !c.checked; });
  await p.fill('#stripForm input[type=number]', '1'); await p.waitForTimeout(200);
  r.dirty = await p.$eval('#stripSettingsPanel', e => e.classList.contains('dirty'));
  await p.evaluate(() => window.ambiToast('test toast', 'ok')); r.toast = await p.$$eval('#toasts .toast', a => a.length);
  const q = await b.newPage(); q.on('pageerror', e => errs.push('el: ' + String(e)));
  await q.goto(process.env.SIM_URL + '/ambi/el#live'); await q.waitForTimeout(2500);
  r.elHealth = await q.evaluate(() => document.getElementById('healthText').textContent);
  /* opened straight on the Bridge tab: the status still updates (the hidden map threw before) */
  const z = await b.newPage(); z.on('pageerror', e => errs.push('bridge: ' + String(e)));
  await z.addInitScript(() => { try { localStorage.setItem('ambi.tab', 'bridge'); } catch (e) {} });
  await z.goto(process.env.SIM_URL + '/ambi#bridge'); await z.waitForTimeout(2500);
  r.bridgeHealth = await z.evaluate(() => document.getElementById('healthText').textContent);
  r.credFolded = await z.$eval('#credentialsPanel', e => !e.open); r.credSum = await z.$eval('#credSum', e => e.textContent);
  r.stripLast = await z.evaluate(() => { const a = document.querySelector('aside.side-panel'); return a && a.lastElementChild && a.lastElementChild.id; });
  console.log(JSON.stringify(r));
  await b.close();
})();
JS
  OUT=$(SIM_URL=$H CHROME=$CHROME NODE_PATH=$NODE_PATH node "$D/p.js" 2>&1 | tail -1)
  echo "    $OUT"
  v() { echo "$OUT" | python3 -c "import json,sys;d=json.load(sys.stdin);print($1)" 2>/dev/null; }
  check "no script errors (English and Greek page)" "[ \"\$(v 'len(d[\"errs\"])')\" = 0 ]"
  check "header: one health chip with a state, RAM chip shown" "[ \"\$(v 'len(d[\"health\"])>3 and d[\"healthState\"]!=\"\" and d[\"ram\"]')\" = True ]"
  check "one bottom selector: lamps, zones, strip, internal" "[ \"\$(v 'd[\"bottomOpts\"]')\" = 'lamps,zones,strip,internal' ]"
  check "connection popover lists recent ESP events" "[ \"\$(v 'd[\"events\"]>=1')\" = True ]"
  check "map settings behind the cog, closed by an outside click" "[ \"\$(v 'd[\"cog\"] and d[\"cogClosed\"]')\" = True ]"
  check "drawer: 5 lamp rows, channel count = 5 (was 3)" "[ \"\$(v 'd[\"lampRows\"]==5 and d[\"drawerChannels\"].strip().startswith(\"5\")')\" = True ]"
  check "stream stopped: last picture kept, hatched, with its age" "[ \"\$(v 'd[\"staleEdge\"]>=1 and \"s\" in d[\"staleTag\"]')\" = True ]"
  check "RAM chip / index jump: Bridge tab, tools group opened, no #card in the address" "[ \"\$(v 'd[\"gotoBridge\"] and d[\"toolsOpen\"] and d[\"address\"] in (\"\",\"#bridge\")')\" = True ]"
  check "Yes / No lists are switches (5) that follow the form values" "[ \"\$(v 'd[\"yn\"]==5 and d[\"ynSync\"]')\" = True ]"
  check "strip form edited: unsaved-changes bar; toasts shown" "[ \"\$(v 'd[\"dirty\"] and d[\"toast\"]>=1')\" = True ]"
  check "v0.75.1: page opened on Bridge: status updates (not Disconnected)" "[ \"\$(v 'd[\"bridgeHealth\"] not in (\"Disconnected\",\"\")')\" = True ]"
  check "v0.75.1: TV connection card folded, its state in the title; strip card last on Live" "[ \"\$(v 'd[\"credFolded\"] and len(d[\"credSum\"])>0 and d[\"stripLast\"]==\"espPanel\"')\" = True ]"
  check "Greek page: health chip in Greek" "[ \"\$(v 'any(0x370<=ord(c)<=0x3ff for c in d[\"elHealth\"])')\" = True ]"
  kill $SND $SIMPID 2>/dev/null; wait $SND $SIMPID 2>/dev/null
fi
rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
