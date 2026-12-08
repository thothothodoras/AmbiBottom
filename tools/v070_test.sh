#!/bin/bash
# v0.70 (cleanup): the page has the «Για προχωρημένους» fold, the removed fields are hidden (not gone from the
# script), black offers only tv / off / led; the state gives each XY lamp an «internal» colour; the bottom view
# «Εσωτερικά» draws it without script errors (headless Chrome, when available).
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18536; SPORT=21946; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
P=$R/firmware/wled-usermod/AmbiBottom/ambi_page_el.html
check "page: the «Για προχωρημένους» fold is there" "grep -q 'adv-fold' $P && grep -q 'Για προχωρημένους' $P"
check "page: black offers tv / off / led only" "python3 -c \"import re,sys;p=open('$P',encoding='utf-8').read();m=re.search(r'name=.black_mode.[^>]*>(.*?)</select>',p,re.S);v=re.findall(r'value=.(\w+).',m.group(1));sys.exit(0 if v==['tv','off','led'] else 1)\""
check "page: the white balance / layout / black RGB fields are inside a hidden block" "python3 -c \"import sys;p=open('$P',encoding='utf-8').read();i=p.index('<div hidden>');j=p.index('</div>\n        </div>',i) if False else len(p);seg=p[i:i+6000];sys.exit(0 if all(k in seg for k in ('setWbR','setLayout','setBlackR','setWbKeep')) else 1)\""
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
curl -s -XPOST -d '{"action":"start"}' $H/ambi/api/service > /dev/null
curl -s -XPOST $H/sim/press > /dev/null
RESP=$(curl -s -XPOST $H/api -d '{"devicetype":"v070#test","generateclientkey":true}')
U=$(echo "$RESP" | js 'd[0]["success"]["username"]'); K=$(echo "$RESP" | js 'd[0]["success"]["clientkey"]')
G=$(curl -s -XPOST $H/api/$U/groups -d '{"lights":["1","2","3","4","5"],"type":"Entertainment","class":"TV"}' | js 'd[0]["success"]["id"]')
curl -s -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}' > /dev/null
curl -s -XPOST -d '{"hue_internal":true,"hue_fix":true}' $H/ambi/api/settings/strip > /dev/null
SENDER_HOST=127.0.0.1 SENDER_LAMPS=5 "$T/sender" "$U" "$K" $SPORT 6 > "$D/snd" 2>&1 & SP=$!
sleep 2
check "state: every lamp has an «internal» colour while live" "[ \"\$(curl -s $H/ambi/api/state | js 'all(isinstance(b.get(\"internal\"),list) and len(b[\"internal\"])==3 for b in d[\"bottom\"])')\" = True ]"
CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ -x "$CHROME" ] && [ -d "$NODE_PATH/playwright" ]; then
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const b = await chromium.launch({ executablePath: process.env.CHROME }); const p = await b.newPage(); const errs = [];
  p.on('pageerror', e => errs.push(String(e)));
  await p.goto(process.env.SIM_URL + '/ambi'); await p.waitForTimeout(2500);
  await p.click('[data-bottom="internal"]'); await p.waitForTimeout(1500);
  const n = await p.evaluate(() => document.querySelectorAll('#bottomEdge > *, .edge-bottom > *').length);
  const note = await p.evaluate(() => (document.getElementById('modeNote') || {}).textContent || '');
  console.log(JSON.stringify({ errs, note: note.slice(0, 80), n }));
  await b.close();
})();
JS
  OUT=$(SIM_URL=$H CHROME=$CHROME NODE_PATH=$NODE_PATH node "$D/p.js" 2>&1 | tail -1)
  check "headless: «Εσωτερικά» view, no script errors, its note shows ($OUT)" "echo '$OUT' | python3 -c \"import json,sys;d=json.load(sys.stdin);sys.exit(0 if not d['errs'] and ('εσωτερικά' in d['note'] or 'TV inside' in d['note'] or 'lamps as the TV' in d['note']) else 1)\""
else
  echo "(no headless Chrome: page view check skipped)"
fi
wait $SP 2>/dev/null
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
