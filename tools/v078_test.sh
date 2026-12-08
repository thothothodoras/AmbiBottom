#!/bin/bash
# v0.78: the power-on white (the near-black white before the boot intro and after it until the TV's picture, at
# most 2 min after the intro; the timer never cuts the intro) and the intro's brightness setting (50-300 %).
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}
HP=18580; SPORT=21980; H=http://127.0.0.1:$HP
HP2=18581; SPORT2=21981; H2=http://127.0.0.1:$HP2
HP3=18582; SPORT3=21982; H3=http://127.0.0.1:$HP3
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
U_H=$R/firmware/wled-usermod/AmbiBottom/usermod_ambibottom.h
SRC=$R/firmware/wled-usermod/AmbiBottom/page/ambi_page.src.html
check "page files up to date" "python3 $T/make_esp_page.py --check > /dev/null"
check "page budget: < 70000 B gz" "[ \$(grep -o 'AMBI_PAGE_GZ_LEN = [0-9]*\|AMBI_PAGE_GZ_LEN [0-9]*' $R/firmware/wled-usermod/AmbiBottom/ambi_page_gz.h | grep -o '[0-9]*\$') -lt 70000 ]"
check "usermod: version v0.78-beta or later" "grep -qE '#define AMBIBOTTOM_VERSION \"v0\.(7[89]|[89][0-9])' $U_H"
check "usermod: the white before Wi-Fi only on a power-on with the intro and auto Start on" "grep -q 'introOn && autoStart && esp_reset_reason() == ESP_RST_POWERON' $U_H && grep -B1 -A2 'bootWhiteBeforeApp(now);' $U_H | grep -q 'if (!app) {'"
check "usermod: the power-on intro starts with the white; the brightness reaches the app" "grep -q 'app->start_intro(left > 0.0 ? left : 0.0, true)' $U_H && grep -q 'app->set_intro_gain(introLevelPct / 100.0)' $U_H"
check "usermod: intro_level_pct 50-300 in the API and WLED's config" "grep -q 'intro_level_50_300' $U_H && grep -q 'top\[F(\"introLevelPct\")\] = introLevelPct' $U_H"
check "page: brightness field (50-300, step 10) sent on save" "grep -q 'id=\"devIntroLevel\" type=\"number\" min=\"50\" max=\"300\" step=\"10\"' $SRC && grep -q 'body.intro_level_pct=iL' $SRC"

st() { curl -s "$1/ambi/api/state"; }
# "<intro t|none> <white?> <mean r,g,b over the strip> <max channel> <left end r,g,b>"
probe() { st "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin);L=(d.get("output") or {}).get("leds") or [];i=d.get("intro")
n=max(1,len(L));m=[sum(c[k] for c in L)/n for k in range(3)]
print((str(i["t"]) if i else "none"),(str(i.get("white")) if i else "-"),",".join("%.2f"%v for v in m),max([max(c[:3]) for c in L] or [0]),
      ",".join(str(v) for v in (L[0][:3] if L else [0,0,0])))'; }
isw() { python3 -c "import sys;r,g,b=map(float,'$1'.split(','));sys.exit(0 if abs(r-1.4)<0.35 and abs(g-1.0)<0.35 and abs(b-0.85)<0.35 else 1)"; }

# 1) power-on: white, intro after 2 s, white after it for 3 s (AMBI_SIM_WHITE_AFTER), then dark
mkdir -p "$D/s1" "$D/s2" "$D/s3"
AMBI_SIM_POWER_ON=2 AMBI_SIM_WHITE_AFTER=3 AMBI_SIM_PROFILE=1 "$SIM" "$D/s1" $HP $SPORT 3 >> "$D/sim1.log" 2>&1 & SIM1=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H/ambi && break; sleep 0.1; done
sleep 1.2; read -r T0 W0 M0 X0 L0 <<< "$(probe $H)"; echo "  before: t=$T0 white=$W0 mean=$M0 max=$X0"
check "power-on, before the intro: the near-black white (black_led 1.4 / 1 / 0.85 on average), intro waiting" "python3 -c 'import sys;sys.exit(0 if float(\"$T0\")<0 else 1)' && [ $W0 = True ] && isw $M0 && [ $X0 -le 3 ]"
sleep 2.5; read -r T1 W1 M1 X1 L1 <<< "$(probe $H)"; echo "  intro: t=$T1 left=$L1 max=$X1"
check "then the intro's colours (left end red)" "python3 -c 'import sys;r,g,b=map(int,\"$L1\".split(\",\"));sys.exit(0 if r>2*g and r>2*b and r>20 else 1)'"
sleep 16.6; read -r T2 W2 M2 X2 L2 <<< "$(probe $H)"; echo "  after: t=$T2 white=$W2 mean=$M2 max=$X2"
check "after the intro: the white again, still in the state (white true)" "[ \"$T2\" != none ] && [ $W2 = True ] && isw $M2 && [ $X2 -le 3 ]"
sleep 4.2; read -r T3 W3 M3 X3 L3 <<< "$(probe $H)"; echo "  later: t=$T3 max=$X3"
check "no TV picture: the white ends after its time, strip dark" "[ \"$T3\" = none ] && [ $X3 -eq 0 ]"
check "log: white until the colours, done + white stays, white off" "L=\$(curl -s $H/ambi/api/log); echo \"\$L\" | grep -q 'the white until the TV' && echo \"\$L\" | grep -q 'the white stays until' && echo \"\$L\" | grep -q 'Boot white off'"
check "the white is not counted as TV streaming in the wear log" "curl -s $H/ambi/api/strip_stats | python3 -c 'import json,sys;d=json.load(sys.stdin);sys.exit(0 if (d[\"since_reset\"].get(\"frames\") or 0)==0 else 1)'"
kill $SIM1 2>/dev/null

# 2) the timer never cuts the intro (white after = 0 s), and the TV's stream ends the white
AMBI_SIM_POWER_ON=0.5 AMBI_SIM_WHITE_AFTER=0 AMBI_SIM_PROFILE=1 "$SIM" "$D/s2" $HP2 $SPORT2 3 >> "$D/sim2.log" 2>&1 & SIM2=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H2/ambi && break; sleep 0.1; done
sleep 15; read -r T4 W4 M4 X4 L4 <<< "$(probe $H2)"; echo "  t=$T4 max=$X4"
check "white after 0 s: the intro still plays at 14.5 s (coloured)" "[ \"$T4\" != none ] && [ $X4 -gt 10 ]"
sleep 4; read -r T5 W5 M5 X5 L5 <<< "$(probe $H2)"
check "... and ends right after its last key (no white left)" "[ \"$T5\" = none ]"
kill $SIM2 2>/dev/null
AMBI_SIM_POWER_ON=0.5 AMBI_SIM_WHITE_AFTER=60 AMBI_SIM_PROFILE=1 "$SIM" "$D/s2" $HP2 $SPORT2 3 >> "$D/sim2b.log" 2>&1 & SIM2=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H2/ambi && break; sleep 0.1; done
curl -s -XPOST $H2/sim/press > /dev/null
RESP=$(curl -s -XPOST $H2/api -d '{"devicetype":"v078#test","generateclientkey":true}')
U=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["username"])'); K=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["clientkey"])')
G=$(curl -s -XPOST $H2/api/$U/groups -d '{"lights":["1","2","3"],"type":"Entertainment","class":"TV"}' | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["id"])')
sleep 18; read -r T6 W6 M6 X6 L6 <<< "$(probe $H2)"
check "after the intro the white waits for the TV" "[ \"$T6\" != none ] && [ $W6 = True ]"
curl -s -XPUT $H2/api/$U/groups/$G -d '{"stream":{"active":true}}' > /dev/null
SENDER_HOST=127.0.0.1 SENDER_LAMPS=3 "$R/tools/sender" "$U" "$K" $SPORT2 25 > "$D/snd" 2>&1 & SND=$!
sleep 3
check "the TV's stream ends the white at once (the TV took over)" "! st $H2 | grep -q '\"intro\"' && curl -s $H2/ambi/api/log | grep -q 'Boot intro: the TV took over'"
kill $SND $SIM2 2>/dev/null

# 3) the brightness setting: API rules, and 150 % is brighter than 100 % (page play, no white)
AMBI_SIM_PROFILE=1 "$SIM" "$D/s3" $HP3 $SPORT3 3 >> "$D/sim3.log" 2>&1 & SIM3=$!  # the user's look: no current limit at 100-150 %
for i in $(seq 1 30); do curl -s -o /dev/null $H3/ambi && break; sleep 0.1; done
lvl() { curl -s $H3/ambi/api/settings/device | python3 -c 'import json,sys;print(json.load(sys.stdin)["intro_level_pct"])'; }
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$1" $H3/ambi/api/settings/device; }
check "intro_level_pct 100 by default" "[ \"\$(lvl)\" = 100 ]"
check "40 / 301 / 150.5 -> 422, unchanged" "[ \"\$(code '{\"intro_level_pct\":40}')\" = 422 ] && [ \"\$(code '{\"intro_level_pct\":301}')\" = 422 ] && [ \"\$(code '{\"intro_level_pct\":150.5}')\" = 422 ] && [ \"\$(lvl)\" = 100 ]"
curl -s -XPOST -d '{"action":"start"}' $H3/ambi/api/service > /dev/null
sumat() { curl -s -XPOST -d '{"play":true}' $H3/ambi/api/intro > /dev/null; sleep 7; st $H3 | python3 -c 'import json,sys;L=json.load(sys.stdin)["output"]["leds"];print(sum(sum(c[:3]) for c in L))'; curl -s -XPOST -d '{"stop":true}' $H3/ambi/api/intro > /dev/null; sleep 2; }
A=$(sumat); code '{"intro_level_pct":150}' > /dev/null; B=$(sumat); echo "  sum at 100 % = $A, at 150 % = $B"
check "150 % saved and the intro is clearly brighter (> 1.4 x)" "[ \"\$(lvl)\" = 150 ] && python3 -c 'import sys;sys.exit(0 if $B > 1.4*$A and $A > 0 else 1)'"
check "the page play keeps no white (strip dark after stop)" "[ \"\$(probe $H3 | cut -d' ' -f4)\" -eq 0 ]"
kill $SIM3 2>/dev/null

CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ ! -x "$CHROME" ] || [ ! -d "$NODE_PATH/playwright" ]; then
  echo "(no headless Chrome: browser checks skipped)"
else
  "$SIM" "$D/s3" $HP3 $SPORT3 3 >> "$D/sim3b.log" 2>&1 & SIM3=$!
  for i in $(seq 1 30); do curl -s -o /dev/null $H3/ambi && break; sleep 0.1; done
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const H = process.env.SIM_URL, out = {}, errs = [];
  const b = await chromium.launch({ executablePath: process.env.CHROME });
  const p = await b.newPage({ viewport: { width: 1440, height: 900 } }); p.on('pageerror', e => errs.push(String(e)));
  for (const lang of ['el', 'en']) {
    await p.goto(H + (lang === 'el' ? '/ambi/el' : '/ambi')); await p.waitForTimeout(2500);
    await p.evaluate(() => window.ambiGoto('espDevPanel')); await p.waitForTimeout(600);
    out[lang] = await p.evaluate(() => { const e = document.getElementById('devIntroLevel'); const r = e.getBoundingClientRect();
      const box = e.closest('.dev-night').getBoundingClientRect();
      return { v: e.value, en: !e.disabled, inside: r.left >= box.left && r.right <= box.right, text: e.closest('span').textContent }; });
  }
  await p.fill('#devIntroLevel', '160');
  let sent = null; p.on('request', r => { if (r.url().endsWith('/settings/device') && r.method() === 'POST') sent = r.postData(); });
  await p.click('#devSave'); await p.waitForTimeout(1500);
  out.sent = sent;
  out.api = await p.evaluate(() => fetch('/ambi/api/settings/device').then(r => r.json()).then(j => j.intro_level_pct));
  out.errs = errs; console.log(JSON.stringify(out)); await b.close();
})();
JS
  CHROME="$CHROME" NODE_PATH="$NODE_PATH" SIM_URL=$H3 timeout 60 node "$D/p.js" > "$D/out.json" 2> "$D/node.err"
  J() { python3 -c "import json,sys;d=json.load(open('$D/out.json'));sys.exit(0 if ($1) else 1)" 2>/dev/null; }
  cat "$D/out.json"; echo
  check "page (el + en): brightness field shows 100, enabled, inside the box; the text names the white" "J 'd[\"el\"][\"v\"]==\"100\" and d[\"el\"][\"en\"] and d[\"el\"][\"inside\"] and d[\"en\"][\"inside\"] and \"λευκό\" in d[\"el\"][\"text\"] and \"white\" in d[\"en\"][\"text\"]'"
  check "page: Save sends only intro_level_pct 160, the ESP keeps it" "J 'json.loads(d[\"sent\"])=={\"intro_level_pct\":160} and d[\"api\"]==160'"
  check "no page errors" "J 'not d[\"errs\"]'"
  kill $SIM3 2>/dev/null
fi
wait 2>/dev/null
echo "v0.78: $OK ok, $BAD failed"; [ $BAD -eq 0 ] && rm -rf "$D" || echo "(logs in $D)"
