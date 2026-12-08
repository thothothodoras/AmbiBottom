#!/bin/bash
# v0.76: the boot intro (the TV's Ambilight start-up flow played by the strip after a power-on, a page button, the
# TV's stream ends it), the «Χρήση LED» bar with faint provisional colours and a visible waiting line, and the
# measure companion / ESP page without Cast (lock / start refused cleanly, greyed on the ESP page).
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18576; SPORT=21976; H=http://127.0.0.1:$HP
HP2=18577; SPORT2=21977; H2=http://127.0.0.1:$HP2; MP=18578
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
U_H=$R/firmware/wled-usermod/AmbiBottom/usermod_ambibottom.h
P=$R/firmware/wled-usermod/AmbiBottom/ambi_page.html
M=$R/companion/measure.html
check "page files up to date" "python3 $T/make_esp_page.py --check > /dev/null"
check "page: no Greek left in the English page (except the EL language link)" "python3 -c \"import re,sys;s=open('$P',encoding='utf-8').read().replace('Ελληνικά','').replace('ΕΛ','');sys.exit(1 if re.search('[\\u0370-\\u03ff]',s) else 0)\""
check "page budget: < 70000 B gz" "[ \$(grep -o 'AMBI_PAGE_GZ_LEN = [0-9]*\|AMBI_PAGE_GZ_LEN [0-9]*' $R/firmware/wled-usermod/AmbiBottom/ambi_page_gz.h | grep -o '[0-9]*\$') -lt 70000 ]"
check "usermod: the intro only on a power-on (not after an update / restart / crash)" "grep -q 'introOn && esp_reset_reason() == ESP_RST_POWERON' $U_H"
check "usermod: intro settings saved in WLED's config and read back" "grep -q 'top\[F(\"introOn\")\] = introOn' $U_H && grep -q 'getJsonValue(top\[F(\"introDelayS\")\]' $U_H"
check "usermod: POST /ambi/api/intro (play / stop)" "grep -q 'post && sub == F(\"/intro\")' $U_H"
check "measure v0.23: lock / remote lock / start without Cast answer «needs Cast»" "grep -q \"const PAGE_VERSION='0.23'\" $M && grep -q \"async function doLock(){\" $M && grep -A1 'async function doLock(){' $M | grep -q 'if(!sess())' && grep -q \"(c==='lock'||c==='start')&&!sess()\" $M"

st() { curl -s "$1/ambi/api/state"; }
# leds at the left end / middle / right end as r,g,b; intro t or none
probe() { st "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin);L=(d.get("output") or {}).get("leds") or [];i=d.get("intro")
n=len(L);f=lambda c:",".join(str(v) for v in c[:3])
print((str(i["t"]) if i else "none")+" "+(f(L[0])+" "+f(L[n//2])+" "+f(L[n-1]) if n else "- - -"))'; }
dom() { python3 -c "import sys;r,g,b=map(int,'$1'.split(','));sys.exit(0 if eval('$2') else 1)"; }

mkdir -p "$D/s1" "$D/s2"
# 1) as after a power-on: Start, intro after 1 s (the user's look: AMBI_SIM_PROFILE)
AMBI_SIM_POWER_ON=1 AMBI_SIM_WHITE_AFTER=0 AMBI_SIM_PROFILE=1 "$SIM" "$D/s1" $HP $SPORT 3 >> "$D/sim1.log" 2>&1 & SIM1=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H/ambi && break; sleep 0.1; done
read -r T0 L0 M0 R0 <<< "$(probe $H)"
check "power-on: the intro waits for its delay first (t < 0; since v0.78 the white shows meanwhile)" "python3 -c 'import sys;sys.exit(0 if float(\"$T0\")<0 else 1)'"
sleep 2.4; read -r T1 L1 M1 R1 <<< "$(probe $H)"; echo "  t=$T1 left=$L1 mid=$M1 right=$R1"
check "intro ~1.5 s: left end red, right end green (the look's matrix keeps green low)" "dom $L1 'r>2*g and r>2*b and r>20' && dom $R1 'g>2*r and g>2*b and g>8'"
check "intro ~1.5 s: the middle mixes both ends (red and green, no blue)" "dom $M1 'r>5 and g>5 and b<max(r,g)'"
sleep 5; read -r T2 L2 M2 R2 <<< "$(probe $H)"; echo "  t=$T2 left=$L2 right=$R2"
check "intro ~6.5 s: left end blue, right end still green" "dom $L2 'b>r and b>g and b>20' && dom $R2 'g>r and g>b'"
sleep 6; read -r T3 L3 M3 R3 <<< "$(probe $H)"; echo "  t=$T3 left=$L3 right=$R3"
check "intro ~12.5 s: right end yellow (red + green, no blue)" "dom $R3 'r>3*b and g>3*b and r>20'"
# v0.79: the intro is 17.2 s
sleep 7; read -r T4 L4 M4 R4 <<< "$(probe $H)"; echo "  t=$T4 left=$L4 right=$R4"
check "intro over after ~17 s: no intro in the state, strip dark" "[ \"$T4\" = none ] && dom $L4 'r+g+b<8' && dom $R4 'r+g+b<8'"
check "log: power-on wait + done" "curl -s $H/ambi/api/log | grep -q 'Boot intro: power-on' && curl -s $H/ambi/api/log | grep -q 'Boot intro done'"
check "the intro is not counted as TV streaming in the wear log" "curl -s $H/ambi/api/strip_stats | python3 -c 'import json,sys;d=json.load(sys.stdin);sys.exit(0 if (d[\"since_reset\"].get(\"frames\") or 0)==0 else 1)'"
kill $SIM1 2>/dev/null

# 2) the page button, the API rules, the TV's stream ends the intro
"$SIM" "$D/s2" $HP2 $SPORT2 3 >> "$D/sim2.log" 2>&1 & SIM2=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H2/ambi && break; sleep 0.1; done
check "POST /intro while stopped: 409 stopped" "[ \"\$(curl -s -o /dev/null -w '%{http_code}' -XPOST -d '{\"play\":true}' $H2/ambi/api/intro)\" = 409 ]"
check "POST /intro without play / stop: 422" "[ \"\$(curl -s -o /dev/null -w '%{http_code}' -XPOST -d '{}' $H2/ambi/api/intro)\" = 422 ]"
check "device settings: intro_on true, intro_delay_s 11.5 by default (v0.77; was 18)" "curl -s $H2/ambi/api/settings/device | python3 -c 'import json,sys;d=json.load(sys.stdin);sys.exit(0 if d[\"intro_on\"] is True and d[\"intro_delay_s\"]==11.5 else 1)'"
curl -s -XPOST -d '{"intro_on":false,"intro_delay_s":12}' $H2/ambi/api/settings/device > /dev/null
check "device settings: intro_on / intro_delay_s saved" "curl -s $H2/ambi/api/settings/device | python3 -c 'import json,sys;d=json.load(sys.stdin);sys.exit(0 if d[\"intro_on\"] is False and d[\"intro_delay_s\"]==12 else 1)'"
curl -s -XPOST -d '{"intro_on":true,"intro_delay_s":11.5}' $H2/ambi/api/settings/device > /dev/null
curl -s -XPOST -d '{"action":"start"}' $H2/ambi/api/service > /dev/null
check "POST /intro play (started, no TV): 200, playing" "[ \"\$(curl -s -o /dev/null -w '%{http_code}' -XPOST -d '{\"play\":true}' $H2/ambi/api/intro)\" = 200 ] && sleep 1 && st $H2 | grep -q '\"intro\"'"
curl -s -XPOST -d '{"stop":true}' $H2/ambi/api/intro > /dev/null; sleep 0.3
check "POST /intro stop: no intro in the state" "! st $H2 | grep -q '\"intro\"'"
curl -s -XPOST -d '{"play":true}' $H2/ambi/api/intro > /dev/null
curl -s -XPOST $H2/sim/press > /dev/null
RESP=$(curl -s -XPOST $H2/api -d '{"devicetype":"v076#test","generateclientkey":true}')
U=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["username"])'); K=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["clientkey"])')
G=$(curl -s -XPOST $H2/api/$U/groups -d '{"lights":["1","2","3"],"type":"Entertainment","class":"TV"}' | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["id"])')
curl -s -XPUT $H2/api/$U/groups/$G -d '{"stream":{"active":true}}' > /dev/null
SENDER_HOST=127.0.0.1 SENDER_LAMPS=3 "$R/tools/sender" "$U" "$K" $SPORT2 25 > "$D/snd" 2>&1 & SND=$!
sleep 2.5
check "the TV's stream ends the intro at once (log: the TV took over)" "! st $H2 | grep -q '\"intro\"' && curl -s $H2/ambi/api/log | grep -q 'Boot intro: the TV took over'"
check "POST /intro while the TV streams: 409 tv_streaming" "curl -s -XPOST -d '{\"play\":true}' $H2/ambi/api/intro | grep -q tv_streaming"

CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ ! -x "$CHROME" ] || [ ! -d "$NODE_PATH/playwright" ]; then
  echo "(no headless Chrome: browser checks skipped)"
else
  (cd "$R/companion" && exec python3 -m http.server $MP --bind 127.0.0.1 > "$D/http.log" 2>&1) & HTTPPID=$!
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const H = process.env.SIM_URL, out = {};
  const b = await chromium.launch({ executablePath: process.env.CHROME, args: ['--disable-web-security'] }); const errs = [];
  const ctx = await b.newContext({ viewport: { width: 1440, height: 900 } });
  // the companion asks for a LAN address (targetAddressSpace 'local'); the simulator is on loopback
  await ctx.addInitScript(() => { const f = window.fetch; window.fetch = (u, o) => { if (o && o.targetAddressSpace) { o = Object.assign({}, o); delete o.targetAddressSpace; } return f(u, o); }; });
  const p = await ctx.newPage(); p.on('pageerror', e => errs.push(String(e)));
  await p.goto(H + '/ambi/el'); await p.waitForTimeout(3500);
  // wear bar: a few seconds of stream = far below 10 eq h -> faint colours + the waiting line
  out.wear = await p.evaluate(() => { const w = document.getElementById('wearWait'), bar = document.getElementById('wearBar');
    return { vis: w.checkVisibility(), text: w.textContent, pre: bar.querySelectorAll('i.pre').length, n: bar.children.length,
      coloured: [...bar.children].filter(i => i.style.background).length }; });
  // device panel: the intro switch, delay, play button (the TV streams now -> refused)
  await p.evaluate(() => window.ambiGoto('espDevPanel')); await p.waitForTimeout(500);
  out.dev = await p.evaluate(() => ({ sw: !!document.getElementById('devIntroSw') || document.getElementById('devIntro').type === 'checkbox',
    checked: document.getElementById('devIntro').checked, delay: document.getElementById('devIntroDelay').value,
    play: !document.getElementById('devIntroPlay').disabled }));
  await p.click('#devIntroPlay'); await p.waitForTimeout(800);
  out.devNoteStreaming = await p.$eval('#devIntroNote', e => e.textContent);
  // the ESP page with a phone that has no Cast: lock / start greyed, a hint in the status
  const post = (u, o) => p.evaluate(([u, o]) => fetch(u, { method: 'POST', body: JSON.stringify(o) }).then(r => r.json()), [u, o]);
  await post('/ambi/api/companion', { status: { text: 'ready', state: 'lock', cast: false, mode: 'quick' }, ack: 0 });
  await p.evaluate(() => window.ambiGoto('espCamPanel')); await p.waitForTimeout(3500);
  out.noCast = await p.evaluate(() => ({ lock: document.getElementById('remLock').disabled, start: document.getElementById('remStart').disabled,
    stop: document.getElementById('remStop').disabled, state: document.getElementById('remState').textContent }));
  await post('/ambi/api/companion', { status: { text: 'ready', state: 'lock', cast: true, mode: 'quick' }, ack: 0 });
  await p.waitForTimeout(3500);
  out.cast = await p.evaluate(() => ({ lock: document.getElementById('remLock').disabled, state: document.getElementById('remState').textContent }));
  // the companion without Cast: a lock from the ESP page is answered «no Cast», not a script error
  const m = await ctx.newPage(); m.on('pageerror', e => errs.push('measure: ' + e));
  await m.goto(process.env.M_URL + '/measure.html#esp=' + H.replace('http://', '')); await m.waitForTimeout(800);
  await m.click('#conGo'); await m.waitForTimeout(1500);
  await m.click('#mmOpen'); await m.waitForTimeout(1200);
  await m.click('#mmRem'); await m.waitForTimeout(2000);
  await post('/ambi/api/companion', { cmd: 'lock' }); await m.waitForTimeout(3000);
  out.measure = await p.evaluate(() => fetch('/ambi/api/companion').then(r => r.json()).then(j => ({ last: j.phone && j.phone.last, text: j.phone && j.phone.text })));
  out.mm = await m.evaluate(() => document.getElementById('mmMsg') ? document.getElementById('mmMsg').textContent : '');
  out.errs = errs; console.log(JSON.stringify(out)); await b.close();
})();
JS
  CHROME="$CHROME" NODE_PATH="$NODE_PATH" SIM_URL=$H2 M_URL=http://127.0.0.1:$MP timeout 90 node "$D/p.js" > "$D/out.json" 2> "$D/node.err"
  J() { python3 -c "import json,sys;d=json.load(open('$D/out.json'));sys.exit(0 if ($1) else 1)" 2>/dev/null; }
  head -c 1500 "$D/out.json"; echo
  check "wear: below 1 eq h the bar stays grey (no alarming early colours), marked provisional" "J 'd[\"wear\"][\"n\"]>0 and d[\"wear\"][\"pre\"]==d[\"wear\"][\"n\"] and d[\"wear\"][\"coloured\"]==0'"
  check "wear: the waiting line is visible and says how far (%)" "J 'd[\"wear\"][\"vis\"] and \"%\" in d[\"wear\"][\"text\"] and \"10\" in d[\"wear\"][\"text\"]'"
  check "device panel: intro switch on, delay 11.5 (v0.77), play button enabled" "J 'd[\"dev\"][\"checked\"] and d[\"dev\"][\"delay\"]==\"11.5\" and d[\"dev\"][\"play\"]'"
  check "device panel: play while the TV streams says so" "J '\"TV\" in d[\"devNoteStreaming\"] and \"Δεν έγινε\" in d[\"devNoteStreaming\"]'"
  check "ESP page, phone without Cast: lock + start greyed, stop not, hint shown" "J 'd[\"noCast\"][\"lock\"] and d[\"noCast\"][\"start\"] and not d[\"noCast\"][\"stop\"] and \"Cast\" in d[\"noCast\"][\"state\"]'"
  check "ESP page, phone with Cast: lock enabled, no hint" "J 'not d[\"cast\"][\"lock\"] and \"πρώτα Cast\" not in d[\"cast\"][\"state\"]'"
  check "companion without Cast: a remote lock answers «no Cast» (no script error)" "J '\"Cast\" in (d[\"measure\"][\"last\"] or \"\") and \"TypeError\" not in (d[\"measure\"][\"text\"] or \"\")'"
  check "no page errors" "J 'not d[\"errs\"]'"
  kill $HTTPPID 2>/dev/null
fi
kill $SND $SIM2 2>/dev/null; wait 2>/dev/null
echo "v0.76: $OK ok, $BAD failed"; [ $BAD -eq 0 ] && rm -rf "$D" || echo "(logs in $D)"
[ $BAD -eq 0 ]
