#!/bin/bash
# v0.74.2 (ESP heap): the page asks the ESP nothing while it is hidden (background tab / minimised browser),
# refreshes at once when it comes back, and checks the JointSpace edit right only while a JointSpace switch
# is on screen (one request, not two at load). Headless Chrome against the simulator.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18542; SPORT=21952; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
P=$R/firmware/wled-usermod/AmbiBottom/ambi_page.html
check "page files up to date" "python3 $T/make_esp_page.py --check > /dev/null"
check "page: no separate jsOnLoad request any more" "! grep -q 'jsOnLoad' $P"
check "page: discovery and ESP log skip a hidden page" "grep -qF \"document.hidden||!onScreen(\\\$('discoveryPanel'))\" $P && grep -qF \"document.hidden||!\\\$('espLog').open\" $P"
CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ ! -x "$CHROME" ] || [ ! -d "$NODE_PATH/playwright" ]; then
  echo "(no headless Chrome: request checks skipped)"
else
  mkdir -p "$D/state"
  "$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
  for i in $(seq 1 30); do curl -s -o /dev/null $H/ambi && break; sleep 0.2; done
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const b = await chromium.launch({ executablePath: process.env.CHROME }); const p = await b.newPage(); const errs = [];
  p.on('pageerror', e => errs.push(String(e)));
  let log = [];
  p.on('request', r => { const u = new URL(r.url()); if (u.pathname.startsWith('/ambi/api/')) log.push({ t: Date.now(), p: u.pathname }); });
  await p.addInitScript(() => { try { localStorage.setItem('ambi.espLog', '1'); localStorage.setItem('ambi.tab', 'live'); } catch (e) {} });
  await p.goto(process.env.SIM_URL + '/ambi#live'); await p.waitForTimeout(4500);
  const cnt = (arr, s) => arr.filter(x => x.p === s).length;
  const r = { errs };
  r.vis_state = cnt(log, '/ambi/api/state'); r.vis_log = cnt(log, '/ambi/api/log'); r.vis_js = cnt(log, '/ambi/api/settings/jointspace');
  await p.evaluate(() => { Object.defineProperty(document, 'hidden', { configurable: true, get: () => true });
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'hidden' }); document.dispatchEvent(new Event('visibilitychange')); });
  await p.waitForTimeout(3500);          /* let anything already in flight finish */
  log = []; await p.waitForTimeout(8000);
  r.hidden = log.map(x => x.p);
  log = []; const t0 = Date.now();
  await p.evaluate(() => { Object.defineProperty(document, 'hidden', { configurable: true, get: () => false });
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'visible' }); document.dispatchEvent(new Event('visibilitychange')); });
  await p.waitForTimeout(400);
  r.back_state_ms = (log.find(x => x.p === '/ambi/api/state') || { t: NaN }).t - t0;
  r.back_log = cnt(log, '/ambi/api/log');
  await p.click('#tabBridge'); await p.waitForTimeout(2500);
  r.bridge_js = cnt(log, '/ambi/api/settings/jointspace');
  /* v0.75.1: the TV connection card is folded by default: it loads when opened */
  await p.evaluate(() => { document.getElementById('credentialsPanel').open = true; }); await p.waitForTimeout(1500);
  r.open_js = cnt(log, '/ambi/api/settings/jointspace') - r.bridge_js;
  r.bridge_note = (document => 0, await p.evaluate(() => (document.getElementById('credentialsNote') || {}).textContent || ''));
  /* v0.75: the ESP log lives in the folded "Tools & diagnosis" group: read only once it is opened */
  r.bridge_log = cnt(log, '/ambi/api/log'); log = [];
  await p.evaluate(() => { const g = document.getElementById('grpTools'); g.open = true; }); await p.waitForTimeout(2500);
  r.tools_log = cnt(log, '/ambi/api/log'); r.tools_disc = cnt(log, '/ambi/api/discovery');
  /* opened straight on the Bridge tab: the card loads at once, the Live switch check does not run */
  const p2 = await b.newPage(); let log2 = [];
  p2.on('pageerror', e => errs.push(String(e)));
  p2.on('request', q => { const u = new URL(q.url()); if (u.pathname === '/ambi/api/settings/jointspace' && q.method() === 'GET') log2.push(u.pathname); });
  await p2.addInitScript(() => { try { localStorage.setItem('ambi.tab', 'bridge'); } catch (e) {} });
  await p2.goto(process.env.SIM_URL + '/ambi#bridge'); await p2.waitForTimeout(3000);
  r.direct_folded_js = log2.length;
  await p2.evaluate(() => { document.getElementById('credentialsPanel').open = true; }); await p2.waitForTimeout(1500);
  r.direct_bridge_js = log2.length;
  r.direct_note = await p2.evaluate(() => (document.getElementById('credentialsNote') || {}).textContent || '');
  console.log(JSON.stringify(r));
  await b.close();
})();
JS
  OUT=$(SIM_URL=$H CHROME=$CHROME NODE_PATH=$NODE_PATH node "$D/p.js" 2>&1 | tail -1)
  echo "    $OUT"
  v() { echo "$OUT" | python3 -c "import json,sys;d=json.load(sys.stdin);print($1)" 2>/dev/null; }
  check "no script errors" "[ \"\$(v 'len(d[\"errs\"])')\" = 0 ]"
  check "visible: state polled (>8 in 4.5 s); v0.75: no ESP log on the Live tab" "[ \"\$(v 'd[\"vis_state\"]>8 and d[\"vis_log\"]==0')\" = True ]"
  check "visible: ONE JointSpace settings request at load on the Live tab (was four)" "[ \"\$(v 'd[\"vis_js\"]')\" = 1 ]"
  check "hidden 8 s: no request to the ESP at all" "[ \"\$(v 'len(d[\"hidden\"])')\" = 0 ]"
  check "back in front: state asked at once (< 300 ms)" "[ \"\$(v '0<=d[\"back_state_ms\"]<300')\" = True ]"
  check "v0.75: Bridge with tools folded: no log / discovery; opened: both read" "[ \"\$(v 'd[\"bridge_log\"]==0 and d[\"tools_log\"]>=1 and d[\"tools_disc\"]>=1')\" = True ]"
  check "Bridge tab opened: TV card folded = no request; opened = one request" "[ \"\$(v 'd[\"bridge_js\"]==0 and d[\"open_js\"]==1 and len(d[\"bridge_note\"])>0')\" = True ]"
  check "page opened on the Bridge tab: nothing until the card is opened, then one request" "[ \"\$(v 'd[\"direct_folded_js\"]==0 and d[\"direct_bridge_js\"]==1 and len(d[\"direct_note\"])>0')\" = True ]"
  kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
fi
rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
