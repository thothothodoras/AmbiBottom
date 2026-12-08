#!/bin/bash
# v0.80: the intro's length is a setting («Διάρκεια εφέ», 13-20 s, default 16.5; only the end moves), and the power-on
# white no longer glides in xy from the colours: they fade in their own xy to near dark, then the white (as the TV).
# NOTE: the pink the user saw (video 22:05) is the blue + yellow MIX in the strip's middle (~25/14/19 with the user's
# look), not the glide - this test does not claim to remove it.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}
HP=18584; SPORT=21984; H=http://127.0.0.1:$HP
HP2=18585; SPORT2=21985; H2=http://127.0.0.1:$HP2
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
U_H=$R/firmware/wled-usermod/AmbiBottom/usermod_ambibottom.h
A=$R/firmware/wled-usermod/lib/AmbiBottomEsp/src/ambi_bottom_app.cpp
SRC=$R/firmware/wled-usermod/AmbiBottom/page/ambi_page.src.html
check "page files up to date" "python3 $T/make_esp_page.py --check > /dev/null"
check "page budget: < 70000 B gz" "[ \$(grep -o 'AMBI_PAGE_GZ_LEN = [0-9]*\|AMBI_PAGE_GZ_LEN [0-9]*' $R/firmware/wled-usermod/AmbiBottom/ambi_page_gz.h | grep -o '[0-9]*\$') -lt 70000 ]"
check "usermod: version v0.80-beta" "grep -q '#define AMBIBOTTOM_VERSION \"v0.80-beta\"' $U_H"
check "usermod: intro_len_s 13-20 (tenths), default 16.5, in WLED's config, reaches the app" "grep -q 'uint16_t introLenDs = 165;' $U_H && grep -q 'intro_len_13_20' $U_H && grep -q 'top\[F(\"introLenS\")\]' $U_H && grep -q 'app->set_intro_length(introLenDs / 10.0)' $U_H"
check "usermod: the pre-app white's limit uses the set length" "grep -q 'introDelayDs / 10.0 + introLenDs / 10.0 + ambi_bottom::App::kIntroWhiteAfterS' $U_H"
check "app: no xy glide to the white (colour or floor only)" "grep -q 'm < kIntroWhiteBelow' $A && ! grep -q 'kBootWhiteX16 / 65535.0 \* (1.0 - a)' $A"
check "page: length field 13-20 step 0.1, sent on save" "grep -q 'id=\"devIntroLen\" type=\"number\" min=\"13\" max=\"20\" step=\"0.1\"' $SRC && grep -q 'body.intro_len_s=iN' $SRC"

st() { curl -s "$1/ambi/api/state"; }
probe() { st "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin);L=(d.get("output") or {}).get("leds") or [];i=d.get("intro")
f=lambda c:",".join(str(v) for v in c[:3])
print((str(i["t"]) if i else "none"),(str(i["length"]) if i else "-"),f(L[0]),f(L[-1]))'; }
dom() { python3 -c "import sys;r,g,b=map(int,'$1'.split(','));sys.exit(0 if eval('$2') else 1)"; }

# 1) power-on with the default length 16.5; sample the right end through the fade-out (no pink)
mkdir -p "$D/s1" "$D/s2"
AMBI_SIM_POWER_ON=1 AMBI_SIM_WHITE_AFTER=30 AMBI_SIM_PROFILE=1 "$SIM" "$D/s1" $HP $SPORT 3 >> "$D/sim1.log" 2>&1 & SIM1=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H/ambi && break; sleep 0.1; done
sleep 15.6; read -r T1 LEN L1 R1 <<< "$(probe $H)"; echo "  t=$T1 length=$LEN left=$L1 right=$R1"
check "default length 16.5 in the state" "[ \"$LEN\" = 16.5 ]"
check "t ~14.6: both ends still full (blue | yellow) - held to 15.1" "dom $L1 'b>r and b>g and b>20' && dom $R1 'r>3*b and g>3*b and r>20'"
# every 50 ms from t ~14.7 to ~17.5: the right end is either warm (r well above b: yellow, dimming to orange) or the dim white (max <= 3)
python3 - "$H" > "$D/fade.txt" <<'PY'
import json, sys, time, urllib.request
h = sys.argv[1]; out = []
t_end = time.time() + 2.8
while time.time() < t_end:
    d = json.load(urllib.request.urlopen(h + "/ambi/api/state"))
    L = d["output"]["leds"] or [[0, 0, 0]]
    i = d.get("intro")
    out.append(((i or {}).get("t"), L[-1][:3], L[len(L) // 2][:3]))
    time.sleep(0.05)
bad = [o for o in out if not (max(o[1]) <= 3 or o[1][0] > 2.5 * o[1][2])]  # warm (yellow -> orange as it dims); pink has blue
bad += [o for o in out if not (max(o[2]) <= 3 or o[2][2] * 1.3 < max(o[2][0], o[2][1]) or o[2][2] >= o[2][0])]
print(len(out), len(bad), bad[:5])
PY
read -r NS NB REST < "$D/fade.txt"; echo "  fade samples=$NS bad=$NB $REST"
check "fade-out at the right end: warm colour (yellow -> orange), then the dim white (samples: $NS)" "[ $NS -gt 20 ] && [ $NB -eq 0 ]"
sleep 0.5; read -r T2 LEN2 L2 R2 <<< "$(probe $H)"; echo "  t=$T2 left=$L2 right=$R2"
check "after 16.5 s: the white (both ends <= 3)" "python3 -c 'import sys;sys.exit(0 if float(\"$T2\")>16.5 else 1)' && dom $L2 'max(r,g,b)<=3' && dom $R2 'max(r,g,b)<=3'"
kill $SIM1 2>/dev/null

# 2) the setting: API rules, and a longer length holds the colours longer (page play)
AMBI_SIM_PROFILE=1 "$SIM" "$D/s2" $HP2 $SPORT2 3 >> "$D/sim2.log" 2>&1 & SIM2=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H2/ambi && break; sleep 0.1; done
len() { curl -s $H2/ambi/api/settings/device | python3 -c 'import json,sys;print(json.load(sys.stdin)["intro_len_s"])'; }
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$1" $H2/ambi/api/settings/device; }
check "intro_len_s 16.5 by default" "[ \"\$(len)\" = 16.5 ]"
check "12.9 / 20.1 -> 422, unchanged; 19.3 saved" "[ \"\$(code '{\"intro_len_s\":12.9}')\" = 422 ] && [ \"\$(code '{\"intro_len_s\":20.1}')\" = 422 ] && [ \"\$(len)\" = 16.5 ] && [ \"\$(code '{\"intro_len_s\":19.3}')\" = 200 ] && [ \"\$(len)\" = 19.3 ]"
curl -s -XPOST -d '{"action":"start"}' $H2/ambi/api/service > /dev/null
curl -s -XPOST -d '{"play":true}' $H2/ambi/api/intro > /dev/null; sleep 17.2
read -r T3 LEN3 L3 R3 <<< "$(probe $H2)"; echo "  19.3 s: t=$T3 length=$LEN3 left=$L3 right=$R3"
check "length 19.3: at t ~17 both ends still full (held to 17.9), length in the state" "[ \"$LEN3\" = 19.3 ] && dom $L3 'b>r and b>g and b>20' && dom $R3 'r>3*b and r>20'"
sleep 3; read -r T4 LEN4 L4 R4 <<< "$(probe $H2)"
check "... and over after 19.3 s" "[ \"$T4\" = none ]"
kill $SIM2 2>/dev/null

CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ ! -x "$CHROME" ] || [ ! -d "$NODE_PATH/playwright" ]; then
  echo "(no headless Chrome: browser checks skipped)"
else
  "$SIM" "$D/s2" $HP2 $SPORT2 3 >> "$D/sim2b.log" 2>&1 & SIM2=$!
  for i in $(seq 1 30); do curl -s -o /dev/null $H2/ambi && break; sleep 0.1; done
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const H = process.env.SIM_URL, out = {}, errs = [];
  const b = await chromium.launch({ executablePath: process.env.CHROME });
  const p = await b.newPage({ viewport: { width: 1440, height: 900 } }); p.on('pageerror', e => errs.push(String(e)));
  for (const lang of ['el', 'en']) {
    await p.goto(H + (lang === 'el' ? '/ambi/el' : '/ambi')); await p.waitForTimeout(2500);
    await p.evaluate(() => window.ambiGoto('espDevPanel')); await p.waitForTimeout(600);
    out[lang] = await p.evaluate(() => { const e = document.getElementById('devIntroLen'); const r = e.getBoundingClientRect();
      const box = e.closest('.dev-night').getBoundingClientRect();
      return { v: e.value, en: !e.disabled, inside: r.left >= box.left && r.right <= box.right, text: e.closest('span').textContent }; });
  }
  await p.fill('#devIntroLen', '16.2'); out.valid = await p.$eval('#devIntroLen', e => e.checkValidity());
  let sent = null; p.on('request', r => { if (r.url().endsWith('/settings/device') && r.method() === 'POST') sent = r.postData(); });
  await p.click('#devSave'); await p.waitForTimeout(1500);
  out.sent = sent;
  out.api = await p.evaluate(() => fetch('/ambi/api/settings/device').then(r => r.json()).then(j => j.intro_len_s));
  out.errs = errs; console.log(JSON.stringify(out)); await b.close();
})();
JS
  CHROME="$CHROME" NODE_PATH="$NODE_PATH" SIM_URL=$H2 timeout 60 node "$D/p.js" > "$D/out.json" 2> "$D/node.err"
  J() { python3 -c "import json,sys;d=json.load(open('$D/out.json'));sys.exit(0 if ($1) else 1)" 2>/dev/null; }
  cat "$D/out.json"; echo
  check "page (el + en): length field shows 16.5, enabled, inside the box, labelled" "J 'd[\"el\"][\"v\"]==\"16.5\" and d[\"el\"][\"en\"] and d[\"el\"][\"inside\"] and d[\"en\"][\"inside\"] and \"διάρκεια\" in d[\"el\"][\"text\"] and \"length\" in d[\"en\"][\"text\"]'"
  check "page: 16.2 valid; Save sends only intro_len_s 16.2, the ESP keeps it" "J 'd[\"valid\"] and json.loads(d[\"sent\"])=={\"intro_len_s\":16.2} and d[\"api\"]==16.2'"
  check "no page errors" "J 'not d[\"errs\"]'"
  kill $SIM2 2>/dev/null
fi
wait 2>/dev/null
echo "v0.80: $OK ok, $BAD failed"; [ $BAD -eq 0 ] && rm -rf "$D" || echo "(logs in $D)"
